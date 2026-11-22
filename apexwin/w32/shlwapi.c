/*
 * shlwapi.c - shlwapi.dll (the shell's light-weight helpers: paths, strings, colours, the
 * registry shortcuts) and dbghelp.dll (crash reporting: programs ask, ApexOS has no symbols).
 */
#include "crt.h"

DWORD WINAPI kernel32_GetFileAttributesW(LPCWSTR Name);
LONG WINAPI advapi32_RegOpenKeyExW(HKEY h, LPCWSTR Sub, DWORD Opts, DWORD Sam, HKEY *Out);
LONG WINAPI advapi32_RegCreateKeyExW(HKEY h, LPCWSTR Sub, DWORD Res, LPWSTR Class, DWORD Opts, DWORD Sam, PVOID Sa, HKEY *Out, LPDWORD Disp);
LONG WINAPI advapi32_RegCloseKey(HKEY h);
LONG WINAPI advapi32_RegDeleteKeyW(HKEY h, LPCWSTR Sub);
LONG WINAPI advapi32_RegDeleteValueW(HKEY h, LPCWSTR Name);
LONG WINAPI advapi32_RegQueryValueExW(HKEY h, LPCWSTR Name, LPDWORD Res, LPDWORD Type, LPBYTE Data, LPDWORD Size);
LONG WINAPI advapi32_RegSetValueExW(HKEY h, LPCWSTR Name, DWORD Res, DWORD Type, const BYTE *Data, DWORD Size);

static long ParseW(LPCWSTR s, LPWSTR *End, int Base)
{
    LPCWSTR p = s;
    while (*p == L' ' || *p == L'\t') p++;
    int neg = 0;
    if (*p == L'-' || *p == L'+') neg = *p++ == L'-';
    if (!Base) Base = (p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) ? 16 : 10;
    if (Base == 16 && p[0] == L'0' && (p[1] == L'x' || p[1] == L'X')) p += 2;
    long v = 0;
    LPCWSTR start = p;
    for (;; p++) {
        int d = (*p >= L'0' && *p <= L'9') ? *p - L'0' : (*p >= L'a' && *p <= L'f') ? *p - L'a' + 10 : (*p >= L'A' && *p <= L'F') ? *p - L'A' + 10 : 99;
        if (d >= Base) break;
        v = v * Base + d;
    }
    if (End) *End = (LPWSTR)(p == start ? s : p);
    return neg ? -v : v;
}
static LPCWSTR FindW(LPCWSTR s, LPCWSTR f)
{
    SIZE_T n = wcslen(f);
    for (; *s; s++) if (!wcsncmp(s, f, n)) return s;
    return n ? NULL : s;
}

#define SLASH(c) ((c) == L'\\' || (c) == L'/')
static WCHAR Up(WCHAR c) { return (c >= L'a' && c <= L'z') ? c - 32 : c; }

/* ------------------------------------------------------------ paths (wide) */
LPWSTR WINAPI shlwapi_PathFindFileNameW(LPCWSTR p)
{
    LPCWSTR r = p;
    for (; p && *p; p++) if ((SLASH(*p) || *p == L':') && p[1] && !SLASH(p[1])) r = p + 1;
    return (LPWSTR)r;
}
LPWSTR WINAPI shlwapi_PathFindExtensionW(LPCWSTR p)
{
    LPCWSTR dot = NULL;
    for (; p && *p; p++) {
        if (SLASH(*p) || *p == L' ') dot = NULL;
        else if (*p == L'.') dot = p;
    }
    return (LPWSTR)(dot ? dot : p);
}
BOOL WINAPI shlwapi_PathIsRelativeW(LPCWSTR p) { return !(p && (SLASH(p[0]) || (p[0] && p[1] == L':'))); }
BOOL WINAPI shlwapi_PathIsUNCW(LPCWSTR p) { return p && SLASH(p[0]) && SLASH(p[1]); }
BOOL WINAPI shlwapi_PathIsNetworkPathW(LPCWSTR p) { return shlwapi_PathIsUNCW(p); }
BOOL WINAPI shlwapi_PathIsRootW(LPCWSTR p)
{
    if (!p) return FALSE;
    if (SLASH(p[0]) && !p[1]) return TRUE;
    return p[0] && p[1] == L':' && SLASH(p[2]) && !p[3];
}
int WINAPI shlwapi_PathGetDriveNumberW(LPCWSTR p)
{
    if (p && p[0] && p[1] == L':') { WCHAR c = Up(p[0]); if (c >= L'A' && c <= L'Z') return c - L'A'; }
    return -1;
}
BOOL WINAPI shlwapi_PathFileExistsW(LPCWSTR p) { return p && kernel32_GetFileAttributesW(p) != INVALID_FILE_ATTRIBUTES; }
BOOL WINAPI shlwapi_PathIsDirectoryW(LPCWSTR p)
{
    DWORD a = p ? kernel32_GetFileAttributesW(p) : INVALID_FILE_ATTRIBUTES;
    return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
}
LPWSTR WINAPI shlwapi_PathAddBackslashW(LPWSTR p)
{
    SIZE_T n = wcslen(p);
    if (n + 1 >= MAX_PATH) return NULL;
    if (!n || !SLASH(p[n - 1])) { p[n++] = L'\\'; p[n] = 0; }
    return p + n;
}
LPWSTR WINAPI shlwapi_PathRemoveBackslashW(LPWSTR p)
{
    SIZE_T n = p ? wcslen(p) : 0;
    if (n && SLASH(p[n - 1]) && !shlwapi_PathIsRootW(p)) p[--n] = 0;
    return p ? p + (n ? n - 1 : 0) : NULL;
}
BOOL WINAPI shlwapi_PathRemoveFileSpecW(LPWSTR p)
{
    if (!p || !*p) return FALSE;
    LPWSTR name = shlwapi_PathFindFileNameW(p);
    if (name == p) {
        if (SLASH(p[0])) { BOOL r = p[1] != 0; p[1] = 0; return r; }
        p[0] = 0;
        return TRUE;
    }
    LPWSTR cut = name;
    if (cut > p && SLASH(cut[-1])) cut--;
    if (cut == p || (cut == p + 2 && p[1] == L':')) cut++;     /* keep "\" and "C:\" */
    BOOL r = *cut != 0;
    *cut = 0;
    return r;
}
VOID WINAPI shlwapi_PathRemoveExtensionW(LPWSTR p) { if (p) *shlwapi_PathFindExtensionW(p) = 0; }
BOOL WINAPI shlwapi_PathAddExtensionW(LPWSTR p, LPCWSTR Ext)
{
    if (!p || *shlwapi_PathFindExtensionW(p)) return FALSE;
    if (!Ext) Ext = L".exe";
    if (wcslen(p) + wcslen(Ext) >= MAX_PATH) return FALSE;
    wcscat(p, Ext);
    return TRUE;
}
BOOL WINAPI shlwapi_PathRenameExtensionW(LPWSTR p, LPCWSTR Ext)
{
    LPWSTR e = shlwapi_PathFindExtensionW(p);
    if ((SIZE_T)(e - p) + wcslen(Ext) >= MAX_PATH) return FALSE;
    wcscpy(e, Ext);
    return TRUE;
}
VOID WINAPI shlwapi_PathStripPathW(LPWSTR p)
{
    LPWSTR n = shlwapi_PathFindFileNameW(p);
    if (n != p) memmove(p, n, (wcslen(n) + 1) * sizeof(WCHAR));
}
BOOL WINAPI shlwapi_PathStripToRootW(LPWSTR p)
{
    if (!p) return FALSE;
    if (p[0] && p[1] == L':') { p[2] = SLASH(p[2]) ? L'\\' : 0; if (p[2]) p[3] = 0; return TRUE; }
    if (SLASH(p[0])) { p[1] = 0; return TRUE; }
    return FALSE;
}
LPWSTR WINAPI shlwapi_PathSkipRootW(LPCWSTR p)
{
    if (!p) return NULL;
    if (p[0] && p[1] == L':' && SLASH(p[2])) return (LPWSTR)p + 3;
    if (SLASH(p[0]) && SLASH(p[1])) {
        LPCWSTR q = p + 2;
        for (int parts = 0; *q && parts < 2; q++) if (SLASH(*q)) parts++;
        return (LPWSTR)q;
    }
    if (SLASH(p[0])) return (LPWSTR)p + 1;
    return NULL;
}
LPWSTR WINAPI shlwapi_PathFindNextComponentW(LPCWSTR p)
{
    if (!p || !*p) return NULL;
    while (*p && !SLASH(*p)) p++;
    return (LPWSTR)(*p ? p + 1 : p);
}
BOOL WINAPI shlwapi_PathIsFileSpecW(LPCWSTR p) { for (; p && *p; p++) if (SLASH(*p) || *p == L':') return FALSE; return TRUE; }

/* "a\.\b\..\c" -> "a\c" */
BOOL WINAPI shlwapi_PathCanonicalizeW(LPWSTR Out, LPCWSTR In)
{
    WCHAR t[MAX_PATH];
    if (!Out || !In || wcslen(In) >= MAX_PATH) return FALSE;
    LPCWSTR s = In;
    SIZE_T n = 0, root = 0;
    if (s[0] && s[1] == L':') { t[n++] = s[0]; t[n++] = L':'; s += 2; }
    if (SLASH(*s)) { t[n++] = L'\\'; s++; }
    root = n;
    while (*s) {
        LPCWSTR e = s;
        while (*e && !SLASH(*e)) e++;
        SIZE_T len = e - s;
        if (len == 1 && s[0] == L'.') { }
        else if (len == 2 && s[0] == L'.' && s[1] == L'.') {
            if (n > root) { n--; while (n > root && t[n - 1] != L'\\') n--; }
        } else {
            if (n > root && t[n - 1] != L'\\') t[n++] = L'\\';
            memcpy(t + n, s, len * sizeof(WCHAR));
            n += len;
        }
        s = *e ? e + 1 : e;
        if (!*e && SLASH(e[-1]) && n > root && t[n - 1] != L'\\') t[n++] = L'\\';
    }
    if (n > root && t[n - 1] == L'\\' && n - 1 > root && !SLASH(In[wcslen(In) - 1])) n--;
    if (!n) t[n++] = L'\\';
    t[n] = 0;
    wcscpy(Out, t);
    return TRUE;
}
LPWSTR WINAPI shlwapi_PathCombineW(LPWSTR Out, LPCWSTR Dir, LPCWSTR File)
{
    WCHAR t[MAX_PATH * 2];
    if (!Out || (!Dir && !File)) return NULL;
    if (!File || !*File) wcsncpy(t, Dir ? Dir : L"", MAX_PATH);
    else if (!Dir || !*Dir || !shlwapi_PathIsRelativeW(File)) {
        if (Dir && Dir[0] && Dir[1] == L':' && SLASH(File[0]) && !SLASH(File[1])) { t[0] = Dir[0]; t[1] = L':'; wcsncpy(t + 2, File, MAX_PATH); }
        else wcsncpy(t, File, MAX_PATH);
    } else {
        wcsncpy(t, Dir, MAX_PATH);
        t[MAX_PATH - 1] = 0;
        SIZE_T n = wcslen(t);
        if (n && !SLASH(t[n - 1])) t[n++] = L'\\';
        wcsncpy(t + n, File, MAX_PATH);
    }
    t[MAX_PATH - 1] = 0;
    if (!shlwapi_PathCanonicalizeW(Out, t)) { Out[0] = 0; return NULL; }
    return Out;
}
BOOL WINAPI shlwapi_PathAppendW(LPWSTR p, LPCWSTR More)
{
    if (!p || !More) return FALSE;
    while (SLASH(*More)) More++;
    WCHAR t[MAX_PATH];
    if (!shlwapi_PathCombineW(t, p, More)) return FALSE;
    wcscpy(p, t);
    return TRUE;
}
BOOL WINAPI shlwapi_PathMatchSpecW(LPCWSTR Name, LPCWSTR Spec)
{
    /* each ;-separated pattern with * and ? (case-insensitive) */
    while (Spec && *Spec) {
        while (*Spec == L' ' || *Spec == L';') Spec++;
        LPCWSTR end = Spec;
        while (*end && *end != L';') end++;
        LPCWSTR n = Name, s = Spec, star = NULL, mark = NULL;
        BOOL ok = TRUE;
        while (*n) {
            if (s < end && (*s == L'?' || Up(*s) == Up(*n))) { s++; n++; }
            else if (s < end && *s == L'*') { star = s++; mark = n; }
            else if (star) { s = star + 1; n = ++mark; }
            else { ok = FALSE; break; }
        }
        while (ok && s < end && (*s == L'*' || *s == L' ')) s++;
        if (ok && s == end) return TRUE;
        Spec = end;
    }
    return FALSE;
}
BOOL WINAPI shlwapi_PathCompactPathExW(LPWSTR Out, LPCWSTR In, UINT Max, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    if (!Out || !In || !Max) return FALSE;
    SIZE_T n = wcslen(In);
    if (n < Max) { wcscpy(Out, In); return TRUE; }
    LPCWSTR name = shlwapi_PathFindFileNameW(In);
    SIZE_T nl = wcslen(name);
    if (nl + 4 >= Max) { wcsncpy(Out, name, Max - 4); Out[Max - 4] = 0; wcscat(Out, L"..."); return TRUE; }
    SIZE_T keep = Max - 1 - nl - 4;
    memcpy(Out, In, keep * sizeof(WCHAR));
    wcscpy(Out + keep, L"...\\");
    wcscat(Out, name);
    return TRUE;
}
VOID WINAPI shlwapi_PathQuoteSpacesW(LPWSTR p)
{
    if (!p || !wcschr(p, L' ')) return;
    SIZE_T n = wcslen(p);
    if (n + 3 > MAX_PATH) return;
    memmove(p + 1, p, (n + 1) * sizeof(WCHAR));
    p[0] = L'"'; p[n + 1] = L'"'; p[n + 2] = 0;
}
VOID WINAPI shlwapi_PathUnquoteSpacesW(LPWSTR p)
{
    SIZE_T n = p ? wcslen(p) : 0;
    if (n >= 2 && p[0] == L'"' && p[n - 1] == L'"') { memmove(p, p + 1, (n - 2) * sizeof(WCHAR)); p[n - 2] = 0; }
}
LPWSTR WINAPI shlwapi_PathGetArgsW(LPCWSTR p)
{
    BOOL q = FALSE;
    for (; *p; p++) { if (*p == L'"') q = !q; else if (*p == L' ' && !q) return (LPWSTR)p + 1; }
    return (LPWSTR)p;
}
VOID WINAPI shlwapi_PathRemoveArgsW(LPWSTR p) { LPWSTR a = shlwapi_PathGetArgsW(p); if (*a) { a[-1] = 0; } }
VOID WINAPI shlwapi_PathRemoveBlanksW(LPWSTR p)
{
    if (!p) return;
    LPWSTR s = p;
    while (*s == L' ') s++;
    memmove(p, s, (wcslen(s) + 1) * sizeof(WCHAR));
    SIZE_T n = wcslen(p);
    while (n && p[n - 1] == L' ') p[--n] = 0;
}
BOOL WINAPI shlwapi_PathIsPrefixW(LPCWSTR Prefix, LPCWSTR Path) { SIZE_T n = wcslen(Prefix); return !_wcsnicmp(Prefix, Path, n); }
int WINAPI shlwapi_PathCommonPrefixW(LPCWSTR a, LPCWSTR b, LPWSTR Out)
{
    int n = 0, last = 0;
    while (a[n] && b[n] && Up(a[n]) == Up(b[n])) { n++; if (SLASH(a[n]) || !a[n]) last = n; }
    if (Out) { memcpy(Out, a, last * sizeof(WCHAR)); Out[last] = 0; }
    return last;
}
BOOL WINAPI shlwapi_PathIsSameRootW(LPCWSTR a, LPCWSTR b) { return shlwapi_PathGetDriveNumberW(a) == shlwapi_PathGetDriveNumberW(b); }
BOOL WINAPI shlwapi_PathIsURLW(LPCWSTR p) { return p && (FindW(p, L"://") != NULL); }
BOOL WINAPI shlwapi_PathMakePrettyW(LPWSTR p) { UNREFERENCED_PARAMETER(p); return TRUE; }
BOOL WINAPI shlwapi_PathSearchAndQualifyW(LPCWSTR p, LPWSTR Out, UINT n)
{
    if (!p || !Out || wcslen(p) >= n) return FALSE;
    wcscpy(Out, p);
    return TRUE;
}
BOOL WINAPI shlwapi_PathRelativePathToW(LPWSTR Out, LPCWSTR From, DWORD FromAttr, LPCWSTR To, DWORD ToAttr)
{
    UNREFERENCED_PARAMETER(FromAttr); UNREFERENCED_PARAMETER(ToAttr);
    if (!Out || !From || !To || shlwapi_PathGetDriveNumberW(From) != shlwapi_PathGetDriveNumberW(To)) return FALSE;
    int common = shlwapi_PathCommonPrefixW(From, To, NULL);
    Out[0] = 0;
    wcscat(Out, L".");
    for (LPCWSTR p = From + common; *p; p++) if (SLASH(*p) && p[1]) wcscat(Out, L"\\..");
    if (To[common]) { if (!SLASH(To[common])) wcscat(Out, L"\\"); wcscat(Out, To + common); }
    return TRUE;
}

/* ------------------------------------------------------------ paths (ANSI): through wide */
#define A1(name, ret, conv) \
    ret WINAPI shlwapi_##name##A(LPSTR p) { WCHAR w[MAX_PATH]; MultiByteToWideCharSimple(p, w); ret r = (ret)shlwapi_##name##W(w); conv; return r; }
static VOID MultiByteToWideCharSimple(LPCSTR a, LPWSTR w) { int i = 0; for (; a && a[i] && i < MAX_PATH - 1; i++) w[i] = (UCHAR)a[i]; w[i] = 0; }
static VOID WideToMultiByteSimple(LPCWSTR w, LPSTR a) { int i = 0; for (; w[i] && i < MAX_PATH - 1; i++) a[i] = (CHAR)w[i]; a[i] = 0; }
LPSTR WINAPI shlwapi_PathFindFileNameA(LPCSTR p)
{
    LPCSTR r = p;
    for (; p && *p; p++) if ((*p == '\\' || *p == '/' || *p == ':') && p[1] && p[1] != '\\' && p[1] != '/') r = p + 1;
    return (LPSTR)r;
}
LPSTR WINAPI shlwapi_PathFindExtensionA(LPCSTR p)
{
    LPCSTR dot = NULL;
    for (; p && *p; p++) { if (*p == '\\' || *p == '/' || *p == ' ') dot = NULL; else if (*p == '.') dot = p; }
    return (LPSTR)(dot ? dot : p);
}
BOOL WINAPI shlwapi_PathIsRelativeA(LPCSTR p) { return !(p && (p[0] == '\\' || p[0] == '/' || (p[0] && p[1] == ':'))); }
BOOL WINAPI shlwapi_PathFileExistsA(LPCSTR p) { WCHAR w[MAX_PATH]; MultiByteToWideCharSimple(p, w); return p && shlwapi_PathFileExistsW(w); }
BOOL WINAPI shlwapi_PathIsDirectoryA(LPCSTR p) { WCHAR w[MAX_PATH]; MultiByteToWideCharSimple(p, w); return p && shlwapi_PathIsDirectoryW(w); }
VOID WINAPI shlwapi_PathRemoveExtensionA(LPSTR p) { if (p) *shlwapi_PathFindExtensionA(p) = 0; }
VOID WINAPI shlwapi_PathStripPathA(LPSTR p) { LPSTR n = shlwapi_PathFindFileNameA(p); if (n != p) memmove(p, n, strlen(n) + 1); }
BOOL WINAPI shlwapi_PathRemoveFileSpecA(LPSTR p)
{
    WCHAR w[MAX_PATH];
    if (!p) return FALSE;
    MultiByteToWideCharSimple(p, w);
    BOOL r = shlwapi_PathRemoveFileSpecW(w);
    WideToMultiByteSimple(w, p);
    return r;
}
LPSTR WINAPI shlwapi_PathAddBackslashA(LPSTR p) { SIZE_T n = strlen(p); if (n + 1 >= MAX_PATH) return NULL; if (!n || (p[n - 1] != '\\' && p[n - 1] != '/')) { p[n++] = '\\'; p[n] = 0; } return p + n; }
LPSTR WINAPI shlwapi_PathCombineA(LPSTR Out, LPCSTR Dir, LPCSTR File)
{
    WCHAR d[MAX_PATH], f[MAX_PATH], o[MAX_PATH];
    MultiByteToWideCharSimple(Dir, d); MultiByteToWideCharSimple(File, f);
    if (!shlwapi_PathCombineW(o, Dir ? d : NULL, File ? f : NULL)) return NULL;
    WideToMultiByteSimple(o, Out);
    return Out;
}
BOOL WINAPI shlwapi_PathAppendA(LPSTR p, LPCSTR More)
{
    WCHAR w[MAX_PATH], m[MAX_PATH];
    MultiByteToWideCharSimple(p, w); MultiByteToWideCharSimple(More, m);
    if (!shlwapi_PathAppendW(w, m)) return FALSE;
    WideToMultiByteSimple(w, p);
    return TRUE;
}
BOOL WINAPI shlwapi_PathCanonicalizeA(LPSTR Out, LPCSTR In)
{
    WCHAR i[MAX_PATH], o[MAX_PATH];
    MultiByteToWideCharSimple(In, i);
    if (!shlwapi_PathCanonicalizeW(o, i)) return FALSE;
    WideToMultiByteSimple(o, Out);
    return TRUE;
}
BOOL WINAPI shlwapi_PathMatchSpecA(LPCSTR Name, LPCSTR Spec)
{
    WCHAR n[MAX_PATH], s[MAX_PATH];
    MultiByteToWideCharSimple(Name, n); MultiByteToWideCharSimple(Spec, s);
    return shlwapi_PathMatchSpecW(n, s);
}
int WINAPI shlwapi_PathGetDriveNumberA(LPCSTR p) { if (p && p[0] && p[1] == ':') { CHAR c = p[0] & ~0x20; if (c >= 'A' && c <= 'Z') return c - 'A'; } return -1; }
BOOL WINAPI shlwapi_PathIsRootA(LPCSTR p) { WCHAR w[MAX_PATH]; MultiByteToWideCharSimple(p, w); return p && shlwapi_PathIsRootW(w); }
VOID WINAPI shlwapi_PathQuoteSpacesA(LPSTR p) { if (!p || !strchr(p, ' ') || strlen(p) + 3 > MAX_PATH) return; SIZE_T n = strlen(p); memmove(p + 1, p, n + 1); p[0] = '"'; p[n + 1] = '"'; p[n + 2] = 0; }
VOID WINAPI shlwapi_PathUnquoteSpacesA(LPSTR p) { SIZE_T n = p ? strlen(p) : 0; if (n >= 2 && p[0] == '"' && p[n - 1] == '"') { memmove(p, p + 1, n - 2); p[n - 2] = 0; } }
BOOL WINAPI shlwapi_PathRenameExtensionA(LPSTR p, LPCSTR Ext) { LPSTR e = shlwapi_PathFindExtensionA(p); if ((SIZE_T)(e - p) + strlen(Ext) >= MAX_PATH) return FALSE; strcpy(e, Ext); return TRUE; }
BOOL WINAPI shlwapi_PathAddExtensionA(LPSTR p, LPCSTR Ext) { if (!p || *shlwapi_PathFindExtensionA(p)) return FALSE; if (!Ext) Ext = ".exe"; if (strlen(p) + strlen(Ext) >= MAX_PATH) return FALSE; strcat(p, Ext); return TRUE; }
LPSTR WINAPI shlwapi_PathGetArgsA(LPCSTR p) { BOOL q = FALSE; for (; *p; p++) { if (*p == '"') q = !q; else if (*p == ' ' && !q) return (LPSTR)p + 1; } return (LPSTR)p; }

/* ------------------------------------------------------------ strings */
LPWSTR WINAPI shlwapi_StrStrIW(LPCWSTR s, LPCWSTR f)
{
    SIZE_T n = wcslen(f);
    for (; s && *s; s++) if (!_wcsnicmp(s, f, n)) return (LPWSTR)s;
    return NULL;
}
LPSTR WINAPI shlwapi_StrStrIA(LPCSTR s, LPCSTR f)
{
    SIZE_T n = strlen(f);
    for (; s && *s; s++) if (!_strnicmp(s, f, n)) return (LPSTR)s;
    return NULL;
}
LPWSTR WINAPI shlwapi_StrStrW(LPCWSTR s, LPCWSTR f) { return (LPWSTR)FindW(s, f); }
LPSTR WINAPI shlwapi_StrStrA(LPCSTR s, LPCSTR f) { return strstr(s, f); }
int WINAPI shlwapi_StrCmpIW(LPCWSTR a, LPCWSTR b) { return _wcsicmp(a, b); }
int WINAPI shlwapi_StrCmpIA(LPCSTR a, LPCSTR b) { return _stricmp(a, b); }
int WINAPI shlwapi_StrCmpW(LPCWSTR a, LPCWSTR b) { return wcscmp(a, b); }
int WINAPI shlwapi_StrCmpNW(LPCWSTR a, LPCWSTR b, int n) { return wcsncmp(a, b, n); }
int WINAPI shlwapi_StrCmpNIW(LPCWSTR a, LPCWSTR b, int n) { return _wcsnicmp(a, b, n); }
int WINAPI shlwapi_StrCmpNIA(LPCSTR a, LPCSTR b, int n) { return _strnicmp(a, b, n); }
int WINAPI shlwapi_StrCmpNA(LPCSTR a, LPCSTR b, int n) { return strncmp(a, b, n); }
int WINAPI shlwapi_StrCmpLogicalW(LPCWSTR a, LPCWSTR b)
{
    /* numbers compare as numbers: "file2" < "file10" */
    while (*a && *b) {
        if (*a >= L'0' && *a <= L'9' && *b >= L'0' && *b <= L'9') {
            ULONGLONG x = 0, y = 0;
            while (*a >= L'0' && *a <= L'9') x = x * 10 + (*a++ - L'0');
            while (*b >= L'0' && *b <= L'9') y = y * 10 + (*b++ - L'0');
            if (x != y) return x < y ? -1 : 1;
            continue;
        }
        WCHAR c = Up(*a), d = Up(*b);
        if (c != d) return c < d ? -1 : 1;
        a++; b++;
    }
    return *a ? 1 : *b ? -1 : 0;
}
LPWSTR WINAPI shlwapi_StrChrW(LPCWSTR s, WCHAR c) { return wcschr(s, c); }
LPSTR WINAPI shlwapi_StrChrA(LPCSTR s, WORD c) { return strchr(s, (CHAR)c); }
LPWSTR WINAPI shlwapi_StrChrIW(LPCWSTR s, WCHAR c) { for (; s && *s; s++) if (Up(*s) == Up(c)) return (LPWSTR)s; return NULL; }
LPWSTR WINAPI shlwapi_StrRChrW(LPCWSTR s, LPCWSTR End, WCHAR c)
{
    LPCWSTR r = NULL;
    for (; s && *s && (!End || s < End); s++) if (*s == c) r = s;
    return (LPWSTR)r;
}
LPSTR WINAPI shlwapi_StrRChrA(LPCSTR s, LPCSTR End, WORD c)
{
    LPCSTR r = NULL;
    for (; s && *s && (!End || s < End); s++) if (*s == (CHAR)c) r = s;
    return (LPSTR)r;
}
LPWSTR WINAPI shlwapi_StrDupW(LPCWSTR s) { return s ? W32DupW(s) : NULL; }
LPSTR WINAPI shlwapi_StrDupA(LPCSTR s) { if (!s) return NULL; SIZE_T n = strlen(s) + 1; LPSTR d = W32Alloc((ULONG)n); if (d) memcpy(d, s, n); return d; }
LPWSTR WINAPI shlwapi_StrCpyW(LPWSTR d, LPCWSTR s) { return wcscpy(d, s); }
LPWSTR WINAPI shlwapi_StrCpyNW(LPWSTR d, LPCWSTR s, int n) { if (n <= 0) return d; wcsncpy(d, s, n - 1); d[n - 1] = 0; return d; }
LPWSTR WINAPI shlwapi_StrCatW(LPWSTR d, LPCWSTR s) { return wcscat(d, s); }
LPWSTR WINAPI shlwapi_StrCatBuffW(LPWSTR d, LPCWSTR s, int n) { SIZE_T l = wcslen(d); if ((int)l < n - 1) { wcsncpy(d + l, s, n - 1 - l); d[n - 1] = 0; } return d; }
LPSTR WINAPI shlwapi_StrCatBuffA(LPSTR d, LPCSTR s, int n) { SIZE_T l = strlen(d); if ((int)l < n - 1) { strncpy(d + l, s, n - 1 - l); d[n - 1] = 0; } return d; }
LPWSTR WINAPI shlwapi_StrNCatW(LPWSTR d, LPCWSTR s, int n) { SIZE_T l = wcslen(d); int i = 0; for (; i < n && s[i]; i++) d[l + i] = s[i]; d[l + i] = 0; return d; }
int WINAPI shlwapi_StrToIntW(LPCWSTR s) { return (int)ParseW(s, NULL, 10); }
int WINAPI shlwapi_StrToIntA(LPCSTR s) { WCHAR w[MAX_PATH]; int i = 0; for (; s[i] && i < MAX_PATH - 1; i++) w[i] = (UCHAR)s[i]; w[i] = 0; return (int)ParseW(w, NULL, 10); }
BOOL WINAPI shlwapi_StrToIntExW(LPCWSTR s, DWORD Flags, int *Out)
{
    LPWSTR end;
    long v = ParseW(s, &end, (Flags & 1) ? 0 : 10);
    if (end == s) return FALSE;
    *Out = (int)v;
    return TRUE;
}
BOOL WINAPI shlwapi_StrTrimW(LPWSTR s, LPCWSTR Chars)
{
    if (!s) return FALSE;
    LPWSTR b = s;
    while (*b && wcschr(Chars, *b)) b++;
    SIZE_T n = wcslen(b);
    while (n && wcschr(Chars, b[n - 1])) n--;
    BOOL changed = b != s || n != wcslen(b);
    memmove(s, b, n * sizeof(WCHAR));
    s[n] = 0;
    return changed;
}
LPWSTR WINAPI shlwapi_StrFormatByteSizeW(LONGLONG n, LPWSTR Out, UINT Size)
{
    static const WCHAR *u[] = { L"bytes", L"KB", L"MB", L"GB", L"TB" };
    ULONGLONG v = n < 0 ? 0 : (ULONGLONG)n, div = 1;
    int i = 0;
    while (v / div >= 1024 && i < 4) { div *= 1024; i++; }
    if (!i) { W32Swprintf(Out, Size, L"%u %s", (UINT)v, u[0]); return Out; }
    ULONGLONG h = v * 100 / div;                    /* hundredths */
    if (h < 1000) W32Swprintf(Out, Size, L"%u.%02u %s", (UINT)(h / 100), (UINT)(h % 100), u[i]);
    else if (h < 10000) W32Swprintf(Out, Size, L"%u.%u %s", (UINT)(h / 100), (UINT)(h % 100 / 10), u[i]);
    else W32Swprintf(Out, Size, L"%u %s", (UINT)(h / 100), u[i]);
    return Out;
}
LPWSTR WINAPI shlwapi_StrFormatByteSizeEx(ULONGLONG n, DWORD Flags, LPWSTR Out, UINT Size) { UNREFERENCED_PARAMETER(Flags); return shlwapi_StrFormatByteSizeW((LONGLONG)n, Out, Size); }
LPSTR WINAPI shlwapi_StrFormatByteSize64A(LONGLONG n, LPSTR Out, UINT Size)
{
    WCHAR w[64];
    shlwapi_StrFormatByteSizeW(n, w, 64);
    W32Utf8FromW(Out, Size, w);
    return Out;
}
LPWSTR WINAPI shlwapi_StrFormatKBSizeW(LONGLONG n, LPWSTR Out, UINT Size) { W32Swprintf(Out, Size, L"%u KB", (UINT)((n + 1023) / 1024)); return Out; }
int WINAPIV shlwapi_wnsprintfW(LPWSTR Out, int Max, LPCWSTR Fmt, ...)
{
    va_list ap;
    va_start(ap, Fmt);
    int r = W32FormatV(Out, NULL, Max, TRUE, Fmt, ap, TRUE);
    va_end(ap);
    return r;
}
int WINAPI shlwapi_wvnsprintfW(LPWSTR Out, int Max, LPCWSTR Fmt, va_list ap) { return W32FormatV(Out, NULL, Max, TRUE, Fmt, ap, TRUE); }

/* ------------------------------------------------------------ colours */
#define HLSMAX 240
VOID WINAPI shlwapi_ColorRGBToHLS(COLORREF c, WORD *H, WORD *L, WORD *S)
{
    int r = c & 0xFF, g = (c >> 8) & 0xFF, b = (c >> 16) & 0xFF;
    int mx = MAX(r, MAX(g, b)), mn = MIN(r, MIN(g, b));
    int l = ((mx + mn) * HLSMAX + 255) / 510, h = 160, s = 0;
    if (mx != mn) {
        int d = mx - mn;
        s = l <= HLSMAX / 2 ? (d * HLSMAX + (mx + mn) / 2) / (mx + mn) : (d * HLSMAX + (510 - mx - mn) / 2) / (510 - mx - mn);
        int rd = ((mx - r) * (HLSMAX / 6) + d / 2) / d, gd = ((mx - g) * (HLSMAX / 6) + d / 2) / d, bd = ((mx - b) * (HLSMAX / 6) + d / 2) / d;
        if (r == mx) h = bd - gd;
        else if (g == mx) h = HLSMAX / 3 + rd - bd;
        else h = 2 * HLSMAX / 3 + gd - rd;
        if (h < 0) h += HLSMAX;
        if (h > HLSMAX) h -= HLSMAX;
    }
    if (H) *H = (WORD)h;
    if (L) *L = (WORD)l;
    if (S) *S = (WORD)s;
}
static int HueToRgb(int n1, int n2, int h)
{
    if (h < 0) h += HLSMAX;
    if (h > HLSMAX) h -= HLSMAX;
    if (h < HLSMAX / 6) return n1 + ((n2 - n1) * h + HLSMAX / 12) / (HLSMAX / 6);
    if (h < HLSMAX / 2) return n2;
    if (h < HLSMAX * 2 / 3) return n1 + ((n2 - n1) * (HLSMAX * 2 / 3 - h) + HLSMAX / 12) / (HLSMAX / 6);
    return n1;
}
COLORREF WINAPI shlwapi_ColorHLSToRGB(WORD H, WORD L, WORD S)
{
    int r, g, b;
    if (!S) r = g = b = L * 255 / HLSMAX;
    else {
        int m2 = L <= HLSMAX / 2 ? (L * (HLSMAX + S) + HLSMAX / 2) / HLSMAX : L + S - (L * S + HLSMAX / 2) / HLSMAX;
        int m1 = 2 * L - m2;
        r = (HueToRgb(m1, m2, H + HLSMAX / 3) * 255 + HLSMAX / 2) / HLSMAX;
        g = (HueToRgb(m1, m2, H) * 255 + HLSMAX / 2) / HLSMAX;
        b = (HueToRgb(m1, m2, H - HLSMAX / 3) * 255 + HLSMAX / 2) / HLSMAX;
    }
    return RGB(MIN(255, MAX(0, r)), MIN(255, MAX(0, g)), MIN(255, MAX(0, b)));
}
COLORREF WINAPI shlwapi_ColorAdjustLuma(COLORREF c, int n, BOOL Scale)
{
    WORD h, l, s;
    shlwapi_ColorRGBToHLS(c, &h, &l, &s);
    int nl = Scale ? (n > 0 ? l + (HLSMAX - l) * n / 1000 : l + l * n / 1000) : l + n;
    return shlwapi_ColorHLSToRGB(h, (WORD)MIN(HLSMAX, MAX(0, nl)), s);
}

/* ------------------------------------------------------------ the registry, in one call */
DWORD WINAPI shlwapi_SHGetValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name, LPDWORD Type, LPVOID Data, LPDWORD Size)
{
    HKEY k;
    LONG r = advapi32_RegOpenKeyExW(h, Sub, 0, 0x20019, &k);
    if (r) return r;
    r = advapi32_RegQueryValueExW(k, Name, NULL, Type, Data, Size);
    advapi32_RegCloseKey(k);
    return r;
}
DWORD WINAPI shlwapi_SHSetValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name, DWORD Type, LPCVOID Data, DWORD Size)
{
    HKEY k;
    LONG r = advapi32_RegCreateKeyExW(h, Sub, 0, NULL, 0, 0x20006, NULL, &k, NULL);
    if (r) return r;
    r = advapi32_RegSetValueExW(k, Name, 0, Type, Data, Size);
    advapi32_RegCloseKey(k);
    return r;
}
DWORD WINAPI shlwapi_SHDeleteKeyW(HKEY h, LPCWSTR Sub) { return advapi32_RegDeleteKeyW(h, Sub); }
DWORD WINAPI shlwapi_SHDeleteValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name)
{
    HKEY k;
    LONG r = advapi32_RegOpenKeyExW(h, Sub, 0, 0x20006, &k);
    if (r) return r;
    r = advapi32_RegDeleteValueW(k, Name);
    advapi32_RegCloseKey(k);
    return r;
}
LONG WINAPI shlwapi_SHRegGetValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name, DWORD Flags, LPDWORD Type, LPVOID Data, LPDWORD Size)
{
    UNREFERENCED_PARAMETER(Flags);
    return shlwapi_SHGetValueW(h, Sub, Name, Type, Data, Size);
}
DWORD WINAPI shlwapi_SHGetValueA(HKEY h, LPCSTR Sub, LPCSTR Name, LPDWORD Type, LPVOID Data, LPDWORD Size)
{
    PWCHAR s = W32DupAtoW(Sub), n = W32DupAtoW(Name);
    DWORD r = shlwapi_SHGetValueW(h, s, n, Type, Data, Size);
    W32Free(s); W32Free(n);
    return r;
}

/* ------------------------------------------------------------ odds and ends */
HRESULT WINAPI shlwapi_AssocQueryStringW(DWORD Flags, DWORD Str, LPCWSTR Assoc, LPCWSTR Extra, LPWSTR Out, DWORD *Size)
{
    UNREFERENCED_PARAMETER(Flags); UNREFERENCED_PARAMETER(Str); UNREFERENCED_PARAMETER(Assoc);
    UNREFERENCED_PARAMETER(Extra); UNREFERENCED_PARAMETER(Out); UNREFERENCED_PARAMETER(Size);
    return 0x80070483;      /* HRESULT_FROM_WIN32(ERROR_NO_ASSOCIATION) */
}
HRESULT WINAPI shlwapi_AssocQueryStringA(DWORD Flags, DWORD Str, LPCSTR Assoc, LPCSTR Extra, LPSTR Out, DWORD *Size)
{
    UNREFERENCED_PARAMETER(Flags); UNREFERENCED_PARAMETER(Str); UNREFERENCED_PARAMETER(Assoc);
    UNREFERENCED_PARAMETER(Extra); UNREFERENCED_PARAMETER(Out); UNREFERENCED_PARAMETER(Size);
    return 0x80070483;
}
BOOL WINAPI shlwapi_IsOS(DWORD Os) { return Os == 0 || Os == 1 || Os == 2 || Os == 19; }  /* OS_WINDOWS/NT/WIN2000ORGREATER/XPORGREATER */
HRESULT WINAPI shlwapi_SHAutoComplete(HWND h, DWORD f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); return 0; }
HRESULT WINAPI shlwapi_HashData(const BYTE *In, DWORD InLen, BYTE *Out, DWORD OutLen)
{
    for (DWORD i = 0; i < OutLen; i++) Out[i] = (BYTE)i;
    for (DWORD i = 0; i < InLen; i++) Out[i % OutLen] = (BYTE)(Out[i % OutLen] * 31 + In[i]);
    return 0;
}
HRESULT WINAPI shlwapi_UrlEscapeW(LPCWSTR In, LPWSTR Out, LPDWORD Len, DWORD Flags)
{
    UNREFERENCED_PARAMETER(Flags);
    SIZE_T n = wcslen(In);
    if (n + 1 > *Len) { *Len = (DWORD)n + 1; return 0x80004003; }
    wcscpy(Out, In);
    *Len = (DWORD)n;
    return 0;
}
HRESULT WINAPI shlwapi_PathCreateFromUrlW(LPCWSTR Url, LPWSTR Path, LPDWORD Len, DWORD Res)
{
    UNREFERENCED_PARAMETER(Res);
    if (_wcsnicmp(Url, L"file:///", 8)) return 0x80070057;
    LPCWSTR s = Url + 8;
    SIZE_T n = wcslen(s);
    if (n + 1 > *Len) { *Len = (DWORD)n + 1; return 0x80004003; }
    for (SIZE_T i = 0; i <= n; i++) Path[i] = s[i] == L'/' ? L'\\' : s[i];
    *Len = (DWORD)n;
    return 0;
}
int WINAPI shlwapi_SHAnsiToUnicode(LPCSTR a, LPWSTR w, int n) { int i = 0; for (; a[i] && i < n - 1; i++) w[i] = (UCHAR)a[i]; if (n > 0) w[i] = 0; return i + 1; }
int WINAPI shlwapi_SHUnicodeToAnsi(LPCWSTR w, LPSTR a, int n) { int i = 0; for (; w[i] && i < n - 1; i++) a[i] = (CHAR)w[i]; if (n > 0) a[i] = 0; return i + 1; }
BOOL WINAPI shlwapi_SHIsLowMemoryMachine(DWORD t) { UNREFERENCED_PARAMETER(t); return FALSE; }
HRESULT WINAPI shlwapi_SHCreateStreamOnFileW(LPCWSTR f, DWORD m, PVOID *o) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(m); if (o) *o = NULL; return 0x80004001; }
HRESULT WINAPI shlwapi_SHCreateStreamOnFileEx(LPCWSTR f, DWORD m, DWORD a, BOOL c, PVOID t, PVOID *o)
{
    UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(t);
    return shlwapi_SHCreateStreamOnFileW(f, m, o);
}
HRESULT WINAPI shlwapi_DllGetVersion(PVOID v) { if (v) { PDWORD d = v; d[1] = 6; d[2] = 0; d[3] = 2600; d[4] = 1; } return 0; }

/* ------------------------------------------------------------ dbghelp.dll: no symbols here */
BOOL WINAPI dbghelp_MiniDumpWriteDump(HANDLE p, DWORD pid, HANDLE f, int type, PVOID e, PVOID u, PVOID c)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(pid); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(type);
    UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(c);
    W32SetLastError(ERROR_NOT_SUPPORTED);
    return FALSE;
}
BOOL WINAPI dbghelp_SymInitialize(HANDLE p, LPCSTR path, BOOL inv) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(path); UNREFERENCED_PARAMETER(inv); return TRUE; }
BOOL WINAPI dbghelp_SymInitializeW(HANDLE p, LPCWSTR path, BOOL inv) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(path); UNREFERENCED_PARAMETER(inv); return TRUE; }
BOOL WINAPI dbghelp_SymCleanup(HANDLE p) { UNREFERENCED_PARAMETER(p); return TRUE; }
DWORD WINAPI dbghelp_SymGetOptions(VOID) { return 0; }
DWORD WINAPI dbghelp_SymSetOptions(DWORD o) { return o; }
BOOL WINAPI dbghelp_SymFromAddr(HANDLE p, ULONGLONG a, PULONGLONG d, PVOID s) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(s); return FALSE; }
BOOL WINAPI dbghelp_SymFromAddrW(HANDLE p, ULONGLONG a, PULONGLONG d, PVOID s) { return dbghelp_SymFromAddr(p, a, d, s); }
BOOL WINAPI dbghelp_SymGetLineFromAddr64(HANDLE p, ULONGLONG a, PDWORD d, PVOID l) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(l); return FALSE; }
BOOL WINAPI dbghelp_SymGetLineFromAddrW64(HANDLE p, ULONGLONG a, PDWORD d, PVOID l) { return dbghelp_SymGetLineFromAddr64(p, a, d, l); }
ULONGLONG WINAPI dbghelp_SymLoadModule64(HANDLE p, HANDLE f, LPCSTR i, LPCSTR m, ULONGLONG b, DWORD s)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(s);
    return b;
}
ULONGLONG WINAPI dbghelp_SymLoadModuleExW(HANDLE p, HANDLE f, LPCWSTR i, LPCWSTR m, ULONGLONG b, DWORD s, PVOID d, DWORD fl)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(m);
    UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(fl);
    return b;
}
BOOL WINAPI dbghelp_StackWalk64(DWORD m, HANDLE p, HANDLE t, PVOID f, PVOID c, PVOID r, PVOID fa, PVOID mb, PVOID tr)
{
    UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(c);
    UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(fa); UNREFERENCED_PARAMETER(mb); UNREFERENCED_PARAMETER(tr);
    return FALSE;
}
BOOL WINAPI dbghelp_StackWalkEx(DWORD m, HANDLE p, HANDLE t, PVOID f, PVOID c, PVOID r, PVOID fa, PVOID mb, PVOID tr, DWORD fl)
{
    UNREFERENCED_PARAMETER(fl);
    return dbghelp_StackWalk64(m, p, t, f, c, r, fa, mb, tr);
}
PVOID WINAPI dbghelp_SymFunctionTableAccess64(HANDLE p, ULONGLONG a) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); return NULL; }
ULONGLONG WINAPI dbghelp_SymGetModuleBase64(HANDLE p, ULONGLONG a) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); return 0; }
BOOL WINAPI dbghelp_SymGetModuleInfo64(HANDLE p, ULONGLONG a, PVOID i) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(i); return FALSE; }
BOOL WINAPI dbghelp_SymGetModuleInfoW64(HANDLE p, ULONGLONG a, PVOID i) { return dbghelp_SymGetModuleInfo64(p, a, i); }
BOOL WINAPI dbghelp_SymSetSearchPathW(HANDLE p, LPCWSTR s) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(s); return TRUE; }
BOOL WINAPI dbghelp_SymRefreshModuleList(HANDLE p) { UNREFERENCED_PARAMETER(p); return TRUE; }
DWORD WINAPI dbghelp_UnDecorateSymbolName(LPCSTR n, LPSTR o, DWORD sz, DWORD f)
{
    UNREFERENCED_PARAMETER(f);
    if (!n || !o || !sz) return 0;
    strncpy(o, n, sz - 1);
    o[sz - 1] = 0;
    return (DWORD)strlen(o);
}
PVOID WINAPI dbghelp_ImageNtHeader(PVOID Base)
{
    PUCHAR b = Base;
    if (!b || b[0] != 'M' || b[1] != 'Z') return NULL;
    return b + *(PLONG)(b + 0x3C);
}
PVOID WINAPI dbghelp_ImageDirectoryEntryToData(PVOID Base, BOOLEAN Mapped, USHORT Dir, PULONG Size)
{
    UNREFERENCED_PARAMETER(Mapped);
    PUCHAR nt = dbghelp_ImageNtHeader(Base);
    if (!nt) return NULL;
    PUCHAR oh = nt + 24;
    BOOLEAN is64 = *(PUSHORT)oh == 0x20B;
    ULONG count = *(PULONG)(oh + (is64 ? 108 : 92));
    if (Dir >= count) return NULL;
    PULONG d = (PULONG)(oh + (is64 ? 112 : 96) + Dir * 8);
    if (Size) *Size = d[1];
    return d[0] ? (PUCHAR)Base + d[0] : NULL;
}
DWORD WINAPI dbghelp_SymAddrIncludeInlineTrace(HANDLE p, ULONGLONG a) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); return 0; }

/* shell32's Vista item interfaces: not here */
HRESULT WINAPI shell32_SHCreateItemFromParsingName(LPCWSTR p, PVOID bc, const VOID *iid, PVOID *o)
{
    UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(bc); UNREFERENCED_PARAMETER(iid);
    if (o) *o = NULL;
    return 0x80004001;      /* E_NOTIMPL */
}
