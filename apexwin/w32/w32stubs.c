/*
 * w32stubs.c - the small DLLs today's programs import for things ApexOS doesn't do (signatures,
 * certificates, input method editors, network state, crypto...): each answers the way Windows
 * does when the thing isn't there, so programs carry on. bcrypt's random numbers are real.
 */
#include "crt.h"

#define U(x) UNREFERENCED_PARAMETER(x)

/* ------------------------------------------------------------ crypt32 */
BOOL WINAPI crypt32_CertCloseStore(PVOID s, DWORD f) { U(s); U(f); return TRUE; }
PVOID WINAPI crypt32_CertFindCertificateInStore(PVOID s, DWORD e, DWORD f, DWORD t, const VOID *p, PVOID prev)
{ U(s); U(e); U(f); U(t); U(p); U(prev); W32SetLastError(0x80092004); return NULL; }   /* CRYPT_E_NOT_FOUND */
BOOL WINAPI crypt32_CertGetCertificateContextProperty(PVOID c, DWORD id, PVOID d, PDWORD n) { U(c); U(id); U(d); U(n); return FALSE; }
DWORD WINAPI crypt32_CertGetNameStringW(PVOID c, DWORD t, DWORD f, PVOID p, LPWSTR o, DWORD n) { U(c); U(t); U(f); U(p); if (o && n) o[0] = 0; return 1; }
DWORD WINAPI crypt32_CertGetNameStringA(PVOID c, DWORD t, DWORD f, PVOID p, LPSTR o, DWORD n) { U(c); U(t); U(f); U(p); if (o && n) o[0] = 0; return 1; }
DWORD WINAPI crypt32_CertNameToStrW(DWORD e, PVOID n, DWORD t, LPWSTR o, DWORD c) { U(e); U(n); U(t); if (o && c) o[0] = 0; return 1; }
BOOL WINAPI crypt32_CryptMsgClose(PVOID m) { U(m); return TRUE; }
BOOL WINAPI crypt32_CryptMsgGetParam(PVOID m, DWORD t, DWORD i, PVOID d, PDWORD n) { U(m); U(t); U(i); U(d); U(n); return FALSE; }
BOOL WINAPI crypt32_CryptQueryObject(DWORD t, const VOID *o, DWORD ct, DWORD ft, DWORD f, PDWORD e, PDWORD c, PDWORD fm, PVOID *s, PVOID *m, const VOID **x)
{ U(t); U(o); U(ct); U(ft); U(f); U(e); U(c); U(fm); U(s); U(m); U(x); W32SetLastError(0x80092009); return FALSE; }
PVOID WINAPI crypt32_CertOpenStore(LPCSTR p, DWORD e, PVOID h, DWORD f, const VOID *x) { U(p); U(e); U(h); U(f); U(x); return NULL; }
PVOID WINAPI crypt32_CertOpenSystemStoreW(PVOID h, LPCWSTR n) { U(h); U(n); return NULL; }
BOOL WINAPI crypt32_CertFreeCertificateContext(PVOID c) { U(c); return TRUE; }
PVOID WINAPI crypt32_CertEnumCertificatesInStore(PVOID s, PVOID p) { U(s); U(p); return NULL; }
BOOL WINAPI crypt32_CryptStringToBinaryA(LPCSTR s, DWORD n, DWORD f, PBYTE b, PDWORD bn, PDWORD sk, PDWORD fl) { U(s); U(n); U(f); U(b); U(bn); U(sk); U(fl); return FALSE; }
BOOL WINAPI crypt32_CryptBinaryToStringA(const BYTE *b, DWORD n, DWORD f, LPSTR s, PDWORD sn) { U(b); U(n); U(f); U(s); U(sn); return FALSE; }
BOOL WINAPI crypt32_CryptProtectData(PVOID in, LPCWSTR d, PVOID e, PVOID r, PVOID p, DWORD f, PVOID out) { U(in); U(d); U(e); U(r); U(p); U(f); U(out); return FALSE; }
BOOL WINAPI crypt32_CryptUnprotectData(PVOID in, LPWSTR *d, PVOID e, PVOID r, PVOID p, DWORD f, PVOID out) { U(in); U(d); U(e); U(r); U(p); U(f); U(out); return FALSE; }

/* ------------------------------------------------------------ wintrust: nothing is signed here */
LONG WINAPI wintrust_WinVerifyTrust(HWND h, PVOID a, PVOID d) { U(h); U(a); U(d); return (LONG)0x800B0100; }  /* TRUST_E_NOSIGNATURE */
LONG WINAPI wintrust_WinVerifyTrustEx(HWND h, PVOID a, PVOID d) { U(h); U(a); U(d); return (LONG)0x800B0100; }
BOOL WINAPI wintrust_CryptCATAdminAcquireContext(PVOID *h, const VOID *g, DWORD f) { U(g); U(f); if (h) *h = NULL; return FALSE; }
BOOL WINAPI wintrust_CryptCATAdminReleaseContext(PVOID h, DWORD f) { U(h); U(f); return TRUE; }

/* ------------------------------------------------------------ imm32: no input method editor */
PVOID WINAPI imm32_ImmGetContext(HWND h) { U(h); return NULL; }
BOOL WINAPI imm32_ImmReleaseContext(HWND h, PVOID c) { U(h); U(c); return TRUE; }
LONG WINAPI imm32_ImmGetCompositionStringW(PVOID c, DWORD i, PVOID b, DWORD n) { U(c); U(i); U(b); U(n); return 0; }
LONG WINAPI imm32_ImmGetCompositionStringA(PVOID c, DWORD i, PVOID b, DWORD n) { U(c); U(i); U(b); U(n); return 0; }
BOOL WINAPI imm32_ImmSetCompositionStringW(PVOID c, DWORD i, PVOID a, DWORD an, PVOID b, DWORD bn) { U(c); U(i); U(a); U(an); U(b); U(bn); return FALSE; }
BOOL WINAPI imm32_ImmSetCompositionWindow(PVOID c, PVOID f) { U(c); U(f); return TRUE; }
BOOL WINAPI imm32_ImmSetCandidateWindow(PVOID c, PVOID f) { U(c); U(f); return TRUE; }
BOOL WINAPI imm32_ImmSetCompositionFontW(PVOID c, PVOID f) { U(c); U(f); return TRUE; }
BOOL WINAPI imm32_ImmSetCompositionFontA(PVOID c, PVOID f) { U(c); U(f); return TRUE; }
BOOL WINAPI imm32_ImmNotifyIME(PVOID c, DWORD a, DWORD i, DWORD v) { U(c); U(a); U(i); U(v); return FALSE; }
LRESULT WINAPI imm32_ImmEscapeW(PVOID k, PVOID c, UINT e, PVOID d) { U(k); U(c); U(e); U(d); return 0; }
PVOID WINAPI imm32_ImmAssociateContext(HWND h, PVOID c) { U(h); U(c); return NULL; }
BOOL WINAPI imm32_ImmAssociateContextEx(HWND h, PVOID c, DWORD f) { U(h); U(c); U(f); return TRUE; }
BOOL WINAPI imm32_ImmGetOpenStatus(PVOID c) { U(c); return FALSE; }
BOOL WINAPI imm32_ImmSetOpenStatus(PVOID c, BOOL o) { U(c); U(o); return TRUE; }
BOOL WINAPI imm32_ImmIsIME(PVOID k) { U(k); return FALSE; }
HWND WINAPI imm32_ImmGetDefaultIMEWnd(HWND h) { U(h); return NULL; }
BOOL WINAPI imm32_ImmDisableIME(DWORD t) { U(t); return TRUE; }
BOOL WINAPI imm32_ImmGetConversionStatus(PVOID c, PDWORD a, PDWORD b) { U(c); if (a) *a = 0; if (b) *b = 0; return TRUE; }

/* ------------------------------------------------------------ sensapi, wininet, iphlpapi: the network */
BOOL WINAPI sensapi_IsNetworkAlive(PDWORD f) { if (f) *f = 1; return TRUE; }   /* NETWORK_ALIVE_LAN */
BOOL WINAPI sensapi_IsDestinationReachableW(LPCWSTR d, PVOID q) { U(d); U(q); return TRUE; }
BOOL WINAPI sensapi_IsDestinationReachableA(LPCSTR d, PVOID q) { U(d); U(q); return TRUE; }
BOOL WINAPI wininet_InternetCrackUrlW(LPCWSTR Url, DWORD Len, DWORD Flags, PVOID Parts) { U(Url); U(Len); U(Flags); U(Parts); W32SetLastError(12006); return FALSE; }
BOOL WINAPI wininet_InternetGetConnectedState(PDWORD f, DWORD r) { U(r); if (f) *f = 0x02; return TRUE; }   /* INTERNET_CONNECTION_LAN */
PVOID WINAPI wininet_InternetOpenW(LPCWSTR a, DWORD t, LPCWSTR p, LPCWSTR b, DWORD f) { U(a); U(t); U(p); U(b); U(f); W32SetLastError(12029); return NULL; }
PVOID WINAPI wininet_InternetOpenA(LPCSTR a, DWORD t, LPCSTR p, LPCSTR b, DWORD f) { U(a); U(t); U(p); U(b); U(f); W32SetLastError(12029); return NULL; }
BOOL WINAPI wininet_InternetCloseHandle(PVOID h) { U(h); return TRUE; }
DWORD WINAPI iphlpapi_GetAdaptersInfo(PVOID i, PULONG n) { U(i); if (n) *n = 0; return 232; }       /* ERROR_NO_DATA */
DWORD WINAPI iphlpapi_GetAdaptersAddresses(ULONG f, ULONG fl, PVOID r, PVOID a, PULONG n) { U(f); U(fl); U(r); U(a); if (n) *n = 0; return 232; }
DWORD WINAPI iphlpapi_GetBestInterface(DWORD a, PDWORD i) { U(a); if (i) *i = 1; return 0; }
DWORD WINAPI iphlpapi_if_nametoindex(LPCSTR n) { U(n); return 0; }

/* ------------------------------------------------------------ bcrypt / advapi crypto: random numbers are real, hashes aren't */
static ULONGLONG RandState;
static ULONGLONG NextRandom(VOID)
{
    if (!RandState) RandState = KeQueryInterruptTimeNs() ^ 0x9E3779B97F4A7C15ull;
    RandState ^= KeQueryInterruptTimeNs();
    RandState ^= RandState << 13; RandState ^= RandState >> 7; RandState ^= RandState << 17;
    return RandState * 0x2545F4914F6CDD1Dull;
}
LONG WINAPI bcrypt_BCryptGenRandom(PVOID Alg, PUCHAR Buf, ULONG Len, ULONG Flags)
{
    U(Alg); U(Flags);
    for (ULONG i = 0; i < Len; i++) Buf[i] = (UCHAR)(NextRandom() >> 24);
    return 0;
}
LONG WINAPI bcrypt_BCryptOpenAlgorithmProvider(PVOID *h, LPCWSTR a, LPCWSTR i, ULONG f) { U(a); U(i); U(f); if (h) *h = (PVOID)1; return 0; }
LONG WINAPI bcrypt_BCryptCloseAlgorithmProvider(PVOID h, ULONG f) { U(h); U(f); return 0; }
BOOL WINAPI advapi32_CryptCreateHash(ULONG_PTR p, DWORD a, ULONG_PTR k, DWORD f, ULONG_PTR *h) { U(p); U(a); U(k); U(f); if (h) *h = 0; W32SetLastError(0x80090008); return FALSE; }
BOOL WINAPI advapi32_CryptHashData(ULONG_PTR h, const BYTE *d, DWORD n, DWORD f) { U(h); U(d); U(n); U(f); return FALSE; }
BOOL WINAPI advapi32_CryptGetHashParam(ULONG_PTR h, DWORD p, PBYTE d, PDWORD n, DWORD f) { U(h); U(p); U(d); U(n); U(f); return FALSE; }
BOOL WINAPI advapi32_CryptDestroyHash(ULONG_PTR h) { U(h); return TRUE; }
BOOL WINAPI advapi32_IsTextUnicode(const VOID *Buf, int Len, LPINT Result)
{
    /* a byte-order mark, or mostly zero high bytes */
    const UCHAR *b = Buf;
    BOOL r = FALSE;
    if (Len >= 2 && b[0] == 0xFF && b[1] == 0xFE) r = TRUE;
    else if (Len >= 4) {
        int zeros = 0, pairs = Len / 2;
        for (int i = 0; i < pairs; i++) if (!b[2 * i + 1] && b[2 * i]) zeros++;
        r = zeros * 4 > pairs * 3;
    }
    if (Result) *Result = r ? 1 : 0;
    return r;
}

/* ------------------------------------------------------------ odds and ends of kernel32 and user32 */
HANDLE WINAPI kernel32_FindFirstStreamW(LPCWSTR f, int l, PVOID d, DWORD r) { U(f); U(l); U(d); U(r); W32SetLastError(38); return INVALID_HANDLE_VALUE; }
BOOL WINAPI kernel32_FindNextStreamW(HANDLE h, PVOID d) { U(h); U(d); W32SetLastError(38); return FALSE; }
VOID WINAPI kernel32_FreeLibraryWhenCallbackReturns(PVOID c, HMODULE m) { U(c); U(m); }
HRESULT WINAPI kernel32_GetApplicationRestartSettings(HANDLE p, LPWSTR c, PDWORD n, PDWORD f) { U(p); U(c); U(n); U(f); return 0x80070490; }
BOOL WINAPI kernel32_ReadDirectoryChangesW(HANDLE h, PVOID b, DWORD n, BOOL s, DWORD f, PDWORD r, PVOID o, PVOID c)
{ U(h); U(b); U(n); U(s); U(f); U(r); U(o); U(c); W32SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
DWORD WINAPI kernel32_QueueUserAPC(PVOID Fn, HANDLE Thread, ULONG_PTR Data) { U(Fn); U(Thread); U(Data); return 0; }
PVOID WINAPI kernel32_RtlPcToFileHeader(PVOID Pc, PVOID *Base)
{
    PW32_PROCESS P = W32CurrentProcess();
    *Base = NULL;
    for (ULONG i = 0; P && i < P->ModuleCount; i++)
        if ((PUCHAR)Pc >= P->Modules[i]->Base && (PUCHAR)Pc < P->Modules[i]->Base + P->Modules[i]->Size) *Base = P->Modules[i]->Base;
    return *Base;
}
PVOID WINAPI ntdll_RtlPcToFileHeader(PVOID Pc, PVOID *Base) { return kernel32_RtlPcToFileHeader(Pc, Base); }
BOOL WINAPI user32_GetComboBoxInfo(HWND h, PVOID Info)
{
    /* { DWORD cbSize; RECT rcItem, rcButton; DWORD stateButton; HWND hwndCombo, hwndItem, hwndList; } */
    if (!Info) return FALSE;
    PUCHAR p = Info;
    DWORD size = *(PDWORD)p;
    memset(p + 4, 0, size > 4 ? size - 4 : 0);
    *(HWND *)(p + (sizeof(PVOID) == 8 ? 40 : 40)) = h;
    return TRUE;
}

/* ------------------------------------------------------------ the rest of the usual set */
BOOL WINAPI userenv_GetUserProfileDirectoryW(HANDLE t, LPWSTR d, PDWORD n)
{
    U(t);
    static const WCHAR p[] = L"C:\\Users\\User";
    if (!n || *n < ARRAYSIZE(p)) { if (n) *n = ARRAYSIZE(p); W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(d, p, sizeof(p));
    return TRUE;
}
BOOL WINAPI userenv_CreateEnvironmentBlock(PVOID *e, HANDLE t, BOOL i) { U(t); U(i); if (e) *e = NULL; return FALSE; }
BOOL WINAPI userenv_DestroyEnvironmentBlock(PVOID e) { U(e); return TRUE; }
LONG WINAPI powrprof_CallNtPowerInformation(int l, PVOID i, ULONG in, PVOID o, ULONG on) { U(l); U(i); U(in); if (o) memset(o, 0, on); return 0; }
BOOLEAN WINAPI powrprof_GetPwrCapabilities(PVOID c) { if (c) memset(c, 0, 76); return TRUE; }
DWORD WINAPI netapi32_NetApiBufferFree(PVOID b) { U(b); return 0; }
DWORD WINAPI netapi32_NetGetJoinInformation(LPCWSTR s, LPWSTR *n, PDWORD t) { U(s); if (n) *n = NULL; if (t) *t = 2; return 0; }
BOOLEAN WINAPI secur32_GetUserNameExW(int f, LPWSTR n, PULONG s) { U(f); U(n); U(s); W32SetLastError(1332); return FALSE; }

/* ------------------------------------------------------------ uxtheme: no visual styles, no animations */
PVOID WINAPI uxtheme_BeginBufferedAnimation(HWND h, HDC d, const RECT *r, DWORD f, PVOID p, PVOID a, HDC *from, HDC *to)
{ U(h); U(d); U(r); U(f); U(p); U(a); if (from) *from = NULL; if (to) *to = NULL; return NULL; }
HRESULT WINAPI uxtheme_EndBufferedAnimation(PVOID a, BOOL u) { U(a); U(u); return 0; }
BOOL WINAPI uxtheme_BufferedPaintRenderAnimation(HWND h, HDC d) { U(h); U(d); return FALSE; }
HRESULT WINAPI uxtheme_BufferedPaintStopAllAnimations(HWND h) { U(h); return 0; }
HRESULT WINAPI uxtheme_GetThemeTransitionDuration(HANDLE t, int p, int f, int to, int prop, PDWORD d) { U(t); U(p); U(f); U(to); U(prop); if (d) *d = 0; return (HRESULT)0x80004001; }
HRESULT WINAPI uxtheme_GetThemeFont(HANDLE t, HDC d, int p, int s, int prop, PVOID f) { U(t); U(d); U(p); U(s); U(prop); U(f); return (HRESULT)0x80004001; }
HRESULT WINAPI uxtheme_DrawThemeTextEx(HANDLE t, HDC d, int p, int s, LPCWSTR x, int n, DWORD f, RECT *r, const VOID *o)
{ U(t); U(d); U(p); U(s); U(x); U(n); U(f); U(r); U(o); return (HRESULT)0x80004001; }
