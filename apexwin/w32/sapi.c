/*
 * sapi.c - the Microsoft Speech API for Windows programs (Milestone 38): SAPI 5 and SAPI 4.
 *
 * Programs that speak through SAPI get ApexOS's voices (apexwin/narrator: Kal, Rick, Sally, Alan),
 * through the same COM objects they'd get on Windows, made here instead of by a registered DLL:
 *
 * SAPI 5 (Windows XP on): SpVoice (ISpVoice: Speak, rate, volume, voices, events, waiting), the
 *   voice tokens (SpObjectTokenCategory, IEnumSpObjectTokens, SpObjectToken and their attributes),
 *   SpFileStream (speaking into a .wav file), and "SAPI.SpVoice" by name for late binding (IDispatch:
 *   Speak, Rate, Volume, WaitUntilDone).
 * SAPI 4 (Windows 95-2000, Microsoft Agent): the TTS enumerator (ITTSEnumW: the voices as modes,
 *   Select), ITTSCentralW (TextData, AudioPause/Resume/Reset, notify sinks) with ITTSAttributesW
 *   (pitch, speed, volume), and the multimedia audio destination.
 *
 * Speaking happens in ApexOS's speech queue (SpkSpeak); each voice object is an "owner" in it.
 * Events and notifications come from a small thread of the program's own, started the first time
 * a voice speaks asynchronously, which watches the voice's jobs.
 */
#include "w32.h"

typedef LONG HRESULT;
#define S_OK 0
#define S_FALSE 1
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_FAIL ((HRESULT)0x80004005)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define SPERR_NOT_FOUND ((HRESULT)0x8004503A)
#define DISP_E_UNKNOWNNAME ((HRESULT)0x80020006)
#define DISP_E_MEMBERNOTFOUND ((HRESULT)0x80020003)
typedef struct { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; } GUID;
typedef const GUID *REFGUID;
typedef ULONGLONG QWORD;

PVOID WINAPI ole32_CoTaskMemAlloc(SIZE_T n);
VOID WINAPI ole32_CoTaskMemFree(PVOID p);
HANDLE WINAPI kernel32_CreateThread(LPSECURITY_ATTRIBUTES sa, SIZE_T Stack, PVOID Start, LPVOID Param, DWORD Flags, LPDWORD Tid);
HANDLE WINAPI kernel32_CreateEventW(LPSECURITY_ATTRIBUTES sa, BOOL Manual, BOOL Initial, LPCWSTR Name);
BOOL WINAPI kernel32_SetEvent(HANDLE h);
BOOL WINAPI kernel32_ResetEvent(HANDLE h);
DWORD WINAPI kernel32_WaitForSingleObject(HANDLE h, DWORD ms);
VOID WINAPI kernel32_Sleep(DWORD ms);
BOOL WINAPI kernel32_CloseHandle(HANDLE h);
HANDLE WINAPI kernel32_CreateFileW(LPCWSTR Name, DWORD Access, DWORD Share, LPSECURITY_ATTRIBUTES sa, DWORD Disp, DWORD Flags, HANDLE Template);
BOOL WINAPI kernel32_ReadFile(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Read, LPOVERLAPPED ov);
BOOL WINAPI kernel32_WriteFile(HANDLE h, LPCVOID Buf, DWORD n, LPDWORD Written, LPOVERLAPPED ov);
DWORD WINAPI kernel32_GetFileSize(HANDLE h, LPDWORD High);
DWORD WINAPI kernel32_SetFilePointer(HANDLE h, LONG d, PLONG hi, DWORD m);

static BOOLEAN Same(REFGUID a, const GUID *b) { return a && !memcmp(a, b, sizeof(GUID)); }
#define G(n, d1, d2, d3, a, b, c, d, e, f, g, h) static const GUID n = { d1, d2, d3, { a, b, c, d, e, f, g, h } }
G(IID_IUnknown,            0x00000000, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_IDispatch,           0x00020400, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
/* SAPI 5 */
G(CLSID_SpVoice,           0x96749377, 0x3391, 0x11D2, 0x9E, 0xE3, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96);
G(CLSID_SpObjectTokenCategory, 0xA910187F, 0x0C7A, 0x45AC, 0x92, 0xCC, 0x59, 0xED, 0xAF, 0xB7, 0x7B, 0x53);
G(CLSID_SpObjectToken,     0xEF411752, 0x3736, 0x4CB4, 0x9C, 0x8C, 0x8E, 0xF4, 0xCC, 0xB5, 0x8E, 0xFE);
G(CLSID_SpFileStream,      0x947812B3, 0x2AE1, 0x4644, 0xBA, 0x86, 0x9E, 0x90, 0xDE, 0xD7, 0xEC, 0x91);
G(IID_ISpVoice,            0x6C44DF74, 0x72B9, 0x4992, 0xA1, 0xEC, 0xEF, 0x99, 0x6E, 0x04, 0x22, 0xD4);
G(IID_ISpEventSource,      0xBE7A9CCE, 0x5F9E, 0x11D2, 0x96, 0x0F, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28);
G(IID_ISpNotifySource,     0x5EFF4AEF, 0x8487, 0x11D2, 0x96, 0x1C, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0x28);
G(IID_ISpDataKey,          0x14056581, 0xE16C, 0x11D2, 0xBB, 0x90, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0xC0);
G(IID_ISpObjectToken,      0x14056589, 0xE16C, 0x11D2, 0xBB, 0x90, 0x00, 0xC0, 0x4F, 0x8E, 0xE6, 0xC0);
G(IID_ISpObjectTokenCategory, 0x2D3D3845, 0x39AF, 0x4850, 0xBB, 0xF9, 0x40, 0xB4, 0x97, 0x80, 0x01, 0x1D);
G(IID_IEnumSpObjectTokens, 0x06B64F9E, 0x7FDA, 0x11D2, 0xB4, 0xF2, 0x00, 0xC0, 0x4F, 0x79, 0x73, 0x96);
G(IID_ISpStream,           0x12E3CCA9, 0x7518, 0x44C5, 0xA5, 0xE7, 0xBA, 0x5A, 0x79, 0xCB, 0x92, 0x9E);
G(IID_ISpStreamFormat,     0xBED530BE, 0x2606, 0x4F4D, 0xA1, 0xC0, 0x54, 0xC5, 0xCD, 0xA5, 0x56, 0x6F);
G(IID_IStream,             0x0000000C, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_ISequentialStream,   0x0C733A30, 0x2A1C, 0x11CE, 0xAD, 0xE5, 0x00, 0xAA, 0x00, 0x44, 0x77, 0x3D);
G(SPDFID_WaveFormatEx,     0xC31ADBAE, 0x527F, 0x4FF5, 0xA2, 0x30, 0xF6, 0x2B, 0xB6, 0x1F, 0xF7, 0x0C);
/* SAPI 4 (the "W" interfaces) */
G(CLSID_TTSEnumerator,     0xD67C0280, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);
G(CLSID_MMAudioDest,       0xCB96B400, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);
G(IID_ITTSEnumW,           0x6B837B20, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSCentralW,        0x28016060, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSAttributesW,     0x1287A280, 0x4A47, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_ITTSNotifySinkW,     0xC0FA8F40, 0x4A46, 0x101B, 0x93, 0x1A, 0x00, 0xAA, 0x00, 0x47, 0xBA, 0x4F);
G(IID_IAudioMultiMediaDevice, 0xB68AD320, 0xC743, 0x11CD, 0x80, 0xE5, 0x00, 0xAA, 0x00, 0x3E, 0x4B, 0x50);
G(SAPI4_ENGINE,            0x41504558, 0x534F, 0x0004, 0xA9, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);   /* "APEXOS" */
G(SAPI4_MODE0,             0x41504558, 0x534F, 0x0104, 0xA9, 0x05, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00);   /* +voice in Data4[7] */

/* ------------------------------------------------------------ text: the program's into the speech queue's */
/* UTF-16 to Latin-1 (what Flite reads), dropping SAPI 5 XML (<...>) or SAPI 4 tags (\Spd=100\) when asked */
static PCHAR Narrow(LPCWSTR Text, SIZE_T Len, BOOLEAN Xml, BOOLEAN Tags4)
{
    PCHAR o = W32Alloc((ULONG)Len + 1);
    if (!o) return NULL;
    ULONG n = 0;
    for (SIZE_T i = 0; i < Len && Text[i]; i++) {
        WCHAR c = Text[i];
        if (Xml && c == '<') { while (i < Len && Text[i] && Text[i] != '>') i++; o[n++] = ' '; continue; }
        if (Tags4 && c == '\\') { i++; while (i < Len && Text[i] && Text[i] != '\\') i++; o[n++] = ' '; continue; }
        if (c == 0x2018 || c == 0x2019) c = '\'';
        else if (c == 0x201C || c == 0x201D) c = '"';
        else if (c == 0x2013 || c == 0x2014) c = '-';
        o[n++] = c < 256 ? (CHAR)c : ' ';
    }
    o[n] = 0;
    return o;
}

/* ------------------------------------------------------------ IUnknown helpers */
typedef struct { const PVOID *Vt; LONG Ref; } OBJ;
#pragma GCC diagnostic ignored "-Wunused-parameter"     /* COM methods take more than they use */
#define UNUSED(...) ((VOID)0)

static PWCHAR CoString(PCSTR s)
{
    SIZE_T n = strlen(s);
    PWCHAR w = ole32_CoTaskMemAlloc((n + 1) * 2);
    if (!w) return NULL;
    for (SIZE_T i = 0; i <= n; i++) w[i] = (UCHAR)s[i];
    return w;
}

/* ============================================================ SAPI 5: tokens */
#define VOICES_KEY "HKEY_LOCAL_MACHINE\\SOFTWARE\\Microsoft\\Speech\\Voices"
typedef struct { const PVOID *Vt; LONG Ref; ULONG Voice; BOOLEAN Attributes; } TOKEN;   /* also the "Attributes" data key */
static const PVOID TokenVt[];
static const PVOID KeyVt[];

static TOKEN *NewToken(ULONG Voice, BOOLEAN Attr)
{
    TOKEN *t = W32Alloc(sizeof(TOKEN));
    if (!t) return NULL;
    t->Vt = Attr ? KeyVt : TokenVt;
    t->Ref = 1;
    t->Voice = Voice;
    t->Attributes = Attr;
    return t;
}

static VOID TokenId(ULONG Voice, PCHAR Out, ULONG Size)
{
    SPK_VOICE_INFO vi;
    SpkVoiceInfo(Voice, &vi);
    _snprintf(Out, Size, VOICES_KEY "\\Tokens\\ApexOS_%s", vi.Id);
}

static HRESULT WINAPI TkQi(TOKEN *t, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ISpDataKey) || (!t->Attributes && Same(g, &IID_ISpObjectToken))) {
        *o = t; t->Ref++; return S_OK;
    }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI TkAddRef(TOKEN *t) { return (ULONG)++t->Ref; }
static ULONG WINAPI TkRelease(TOKEN *t) { LONG r = --t->Ref; if (!r) W32Free(t); return (ULONG)r; }
static HRESULT WINAPI TkSetData(TOKEN *t, LPCWSTR n, ULONG c, const BYTE *d) { UNUSED(t, n, d); UNREFERENCED_PARAMETER(c); return E_FAIL; }
static HRESULT WINAPI TkGetData(TOKEN *t, LPCWSTR n, ULONG *c, BYTE *d) { UNUSED(t, n, c, d); return SPERR_NOT_FOUND; }
static HRESULT WINAPI TkSetString(TOKEN *t, LPCWSTR n, LPCWSTR v) { UNUSED(t, n, v); return E_FAIL; }
static HRESULT WINAPI TkGetString(TOKEN *t, LPCWSTR Name, LPWSTR *Out)
{
    if (!Out) return E_POINTER;
    *Out = NULL;
    SPK_VOICE_INFO vi;
    if (!SpkVoiceInfo(t->Voice, &vi)) return SPERR_NOT_FOUND;
    CHAR n[40] = "";
    for (int i = 0; Name && Name[i] && i < 39; i++) { n[i] = (CHAR)Name[i]; n[i + 1] = 0; }
    PCSTR v = NULL;
    if (!t->Attributes) {
        /* the token's default value and its language-numbered one are its description */
        if (!n[0] || !_stricmp(n, vi.Language) || !_stricmp(n, "409") || !_stricmp(n, "809")) v = vi.Name;
        else if (!_stricmp(n, "CLSID")) v = "{96749377-3391-11D2-9EE3-00C04F797396}";
    } else {
        if (!_stricmp(n, "Name")) v = vi.Name;
        else if (!_stricmp(n, "Gender")) v = vi.Gender;
        else if (!_stricmp(n, "Age")) v = vi.Age;
        else if (!_stricmp(n, "Language")) v = vi.Language;
        else if (!_stricmp(n, "Vendor")) v = vi.Vendor;
    }
    if (!v) return SPERR_NOT_FOUND;
    *Out = CoString(v);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT WINAPI TkSetDword(TOKEN *t, LPCWSTR n, DWORD v) { UNUSED(t, n); UNREFERENCED_PARAMETER(v); return E_FAIL; }
static HRESULT WINAPI TkGetDword(TOKEN *t, LPCWSTR n, DWORD *v) { UNUSED(t, n, v); return SPERR_NOT_FOUND; }
static HRESULT WINAPI TkOpenKey(TOKEN *t, LPCWSTR Name, TOKEN **Out)
{
    if (!Out) return E_POINTER;
    *Out = NULL;
    if (t->Attributes || !Name) return SPERR_NOT_FOUND;
    static const WCHAR attr[] = L"Attributes";
    if (_wcsicmp(Name, attr)) return SPERR_NOT_FOUND;
    *Out = NewToken(t->Voice, TRUE);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT WINAPI TkCreateKey(TOKEN *t, LPCWSTR n, PVOID *o) { UNUSED(t, n); if (o) *o = NULL; return E_FAIL; }
static HRESULT WINAPI TkDeleteKey(TOKEN *t, LPCWSTR n) { UNUSED(t, n); return E_FAIL; }
static HRESULT WINAPI TkDeleteValue(TOKEN *t, LPCWSTR n) { UNUSED(t, n); return E_FAIL; }
static HRESULT WINAPI TkEnumKeys(TOKEN *t, ULONG i, LPWSTR *o)
{
    if (!o) return E_POINTER;
    *o = NULL;
    if (t->Attributes || i) return SPERR_NOT_FOUND;
    *o = CoString("Attributes");
    return S_OK;
}
static HRESULT WINAPI TkEnumValues(TOKEN *t, ULONG i, LPWSTR *o)
{
    static const PCSTR attrs[] = { "Name", "Gender", "Age", "Language", "Vendor" };
    if (!o) return E_POINTER;
    *o = NULL;
    if (!t->Attributes || i >= ARRAYSIZE(attrs)) return SPERR_NOT_FOUND;
    *o = CoString(attrs[i]);
    return S_OK;
}
/* ISpObjectToken */
static HRESULT WINAPI TkSetId(TOKEN *t, LPCWSTR Category, LPCWSTR Id, BOOL Create)
{
    UNUSED(Category); UNREFERENCED_PARAMETER(Create);
    if (!Id) return E_INVALIDARG;
    for (ULONG v = 0; v < SpkVoiceCount(); v++) {
        CHAR id[160];
        TokenId(v, id, sizeof(id));
        ULONG k = 0;
        while (id[k] && Id[k] && (WCHAR)(UCHAR)id[k] == Id[k]) k++;
        if (!id[k] && !Id[k]) { t->Voice = v; return S_OK; }
    }
    return SPERR_NOT_FOUND;
}
static HRESULT WINAPI TkGetId(TOKEN *t, LPWSTR *Out)
{
    if (!Out) return E_POINTER;
    CHAR id[160];
    TokenId(t->Voice, id, sizeof(id));
    *Out = CoString(id);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT NewCategory(PVOID *Out);
static HRESULT WINAPI TkGetCategory(TOKEN *t, PVOID *Out) { UNUSED(t); return NewCategory(Out); }
static HRESULT SapiCreate(REFGUID Clsid, REFGUID Iid, PVOID *Out);
static HRESULT WINAPI TkCreateInstance(TOKEN *t, PVOID Outer, DWORD Ctx, REFGUID Iid, PVOID *Out)
{
    UNUSED(t, Outer); UNREFERENCED_PARAMETER(Ctx);
    return SapiCreate(&CLSID_SpVoice, Iid, Out);
}
static HRESULT WINAPI TkStorageFile(TOKEN *t, REFGUID c, LPCWSTR a, LPCWSTR b, ULONG f, LPWSTR *o) { UNUSED(t, c, a, b); UNREFERENCED_PARAMETER(f); if (o) *o = NULL; return E_NOTIMPL; }
static HRESULT WINAPI TkRemoveStorage(TOKEN *t, REFGUID c, LPCWSTR k, BOOL d) { UNUSED(t, c, k); UNREFERENCED_PARAMETER(d); return E_NOTIMPL; }
static HRESULT WINAPI TkRemove(TOKEN *t, REFGUID c) { UNUSED(t, c); return E_FAIL; }
static HRESULT WINAPI TkIsUi(TOKEN *t, LPCWSTR a, PVOID b, ULONG c, PVOID d, BOOL *s) { UNUSED(t, a, b, d); UNREFERENCED_PARAMETER(c); if (s) *s = FALSE; return S_OK; }
static HRESULT WINAPI TkDisplayUi(TOKEN *t, HWND h, LPCWSTR a, LPCWSTR b, PVOID c, ULONG d, PVOID e) { UNUSED(t, h, a, b, c, e); UNREFERENCED_PARAMETER(d); return E_NOTIMPL; }

/* "Gender=Female;Language=409": does the voice match all of them? */
static BOOLEAN Matches(ULONG Voice, LPCWSTR Attrs)
{
    if (!Attrs || !*Attrs) return TRUE;
    SPK_VOICE_INFO vi;
    if (!SpkVoiceInfo(Voice, &vi)) return FALSE;
    CHAR a[256];
    ULONG n = 0;
    for (; Attrs[n] && n < 255; n++) a[n] = (CHAR)Attrs[n];
    a[n] = 0;
    for (PCHAR p = a; *p;) {
        PCHAR end = strchr(p, ';');
        if (end) *end = 0;
        PCHAR eq = strchr(p, '=');
        BOOLEAN neg = eq && eq > p && eq[-1] == '!';
        if (eq) {
            *eq = 0;
            if (neg) eq[-1] = 0;
            PCSTR have = !_stricmp(p, "Gender") ? vi.Gender : !_stricmp(p, "Name") ? vi.Name : !_stricmp(p, "Language") ? vi.Language :
                         !_stricmp(p, "Age") ? vi.Age : !_stricmp(p, "Vendor") ? vi.Vendor : NULL;
            BOOLEAN ok = have && (!_stricmp(have, eq + 1) || (!_stricmp(p, "Language") && strstr(eq + 1, have)));
            if (have && ok == neg) return FALSE;
        }
        if (!end) break;
        p = end + 1;
    }
    return TRUE;
}
static HRESULT WINAPI TkMatches(TOKEN *t, LPCWSTR Attrs, BOOL *Out) { if (Out) *Out = Matches(t->Voice, Attrs); return S_OK; }

static const PVOID TokenVt[] = { TkQi, TkAddRef, TkRelease, TkSetData, TkGetData, TkSetString, TkGetString, TkSetDword, TkGetDword,
    TkOpenKey, TkCreateKey, TkDeleteKey, TkDeleteValue, TkEnumKeys, TkEnumValues,
    TkSetId, TkGetId, TkGetCategory, TkCreateInstance, TkStorageFile, TkRemoveStorage, TkRemove, TkIsUi, TkDisplayUi, TkMatches };
static const PVOID KeyVt[] = { TkQi, TkAddRef, TkRelease, TkSetData, TkGetData, TkSetString, TkGetString, TkSetDword, TkGetDword,
    TkOpenKey, TkCreateKey, TkDeleteKey, TkDeleteValue, TkEnumKeys, TkEnumValues };

/* ------------------------------------------------------------ IEnumSpObjectTokens */
typedef struct { const PVOID *Vt; LONG Ref; ULONG Pos, Count; ULONG Voice[16]; } TOKENENUM;
static const PVOID EnumVt[];
static TOKENENUM *NewEnum(LPCWSTR Required, LPCWSTR Optional)
{
    TOKENENUM *e = W32Alloc(sizeof(TOKENENUM));
    if (!e) return NULL;
    e->Vt = EnumVt;
    e->Ref = 1;
    /* the matching ones; the ones that also match the optional attributes first */
    for (int pass = 0; pass < 2; pass++)
        for (ULONG v = 0; v < SpkVoiceCount() && e->Count < 16; v++)
            if (Matches(v, Required) && (Matches(v, Optional) == (pass == 0)) ) e->Voice[e->Count++] = v;
    return e;
}
static HRESULT WINAPI EnQi(TOKENENUM *e, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_IEnumSpObjectTokens)) { *o = e; e->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI EnAddRef(TOKENENUM *e) { return (ULONG)++e->Ref; }
static ULONG WINAPI EnRelease(TOKENENUM *e) { LONG r = --e->Ref; if (!r) W32Free(e); return (ULONG)r; }
static HRESULT WINAPI EnNext(TOKENENUM *e, ULONG n, TOKEN **Out, ULONG *Got)
{
    ULONG k = 0;
    while (k < n && e->Pos < e->Count) Out[k++] = NewToken(e->Voice[e->Pos++], FALSE);
    if (Got) *Got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI EnSkip(TOKENENUM *e, ULONG n) { e->Pos = MIN(e->Pos + n, e->Count); return e->Pos < e->Count ? S_OK : S_FALSE; }
static HRESULT WINAPI EnReset(TOKENENUM *e) { e->Pos = 0; return S_OK; }
static HRESULT WINAPI EnClone(TOKENENUM *e, TOKENENUM **Out)
{
    TOKENENUM *c = W32Alloc(sizeof(TOKENENUM));
    if (!c) return E_OUTOFMEMORY;
    *c = *e;
    c->Ref = 1;
    *Out = c;
    return S_OK;
}
static HRESULT WINAPI EnItem(TOKENENUM *e, ULONG i, TOKEN **Out)
{
    if (!Out) return E_POINTER;
    if (i >= e->Count) { *Out = NULL; return SPERR_NOT_FOUND; }
    *Out = NewToken(e->Voice[i], FALSE);
    return S_OK;
}
static HRESULT WINAPI EnCount(TOKENENUM *e, ULONG *n) { if (n) *n = e->Count; return S_OK; }
static const PVOID EnumVt[] = { EnQi, EnAddRef, EnRelease, EnNext, EnSkip, EnReset, EnClone, EnItem, EnCount };

/* ------------------------------------------------------------ ISpObjectTokenCategory (voices only) */
typedef struct { const PVOID *Vt; LONG Ref; } CATEGORY;
static const PVOID CatVt[];
static HRESULT WINAPI CaQi(CATEGORY *c, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ISpDataKey) || Same(g, &IID_ISpObjectTokenCategory)) { *o = c; c->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI CaAddRef(CATEGORY *c) { return (ULONG)++c->Ref; }
static ULONG WINAPI CaRelease(CATEGORY *c) { LONG r = --c->Ref; if (!r) W32Free(c); return (ULONG)r; }
static HRESULT WINAPI CaNo(CATEGORY *c) { UNUSED(c); return SPERR_NOT_FOUND; }
static HRESULT WINAPI CaNoOut2(CATEGORY *c, PVOID a, PVOID *o) { UNUSED(c, a); if (o) *o = NULL; return SPERR_NOT_FOUND; }
static HRESULT WINAPI CaNoOut3(CATEGORY *c, PVOID a, PVOID b, PVOID *o) { UNUSED(c, a, b); if (o) *o = NULL; return SPERR_NOT_FOUND; }
static HRESULT WINAPI CaSetId(CATEGORY *c, LPCWSTR Id, BOOL Create)
{
    UNUSED(c); UNREFERENCED_PARAMETER(Create);
    /* the voices; anything else (audio outputs, recognizers) ApexOS doesn't have */
    static const WCHAR voices[] = L"Voices";
    if (!Id) return E_INVALIDARG;
    SIZE_T n = wcslen(Id);
    if (n >= 6 && !_wcsicmp(Id + n - 6, voices)) return S_OK;
    return SPERR_NOT_FOUND;
}
static HRESULT WINAPI CaGetId(CATEGORY *c, LPWSTR *o) { UNUSED(c); if (!o) return E_POINTER; *o = CoString(VOICES_KEY); return S_OK; }
static HRESULT WINAPI CaGetDataKey(CATEGORY *c, ULONG l, PVOID *o) { UNUSED(c); UNREFERENCED_PARAMETER(l); if (o) *o = NULL; return SPERR_NOT_FOUND; }
static HRESULT WINAPI CaEnumTokens(CATEGORY *c, LPCWSTR Req, LPCWSTR Opt, TOKENENUM **Out)
{
    UNUSED(c);
    if (!Out) return E_POINTER;
    *Out = NewEnum(Req, Opt);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
static HRESULT WINAPI CaSetDefault(CATEGORY *c, LPCWSTR Id) { UNUSED(c, Id); return S_OK; }
static HRESULT WINAPI CaGetDefault(CATEGORY *c, LPWSTR *o)
{
    UNUSED(c);
    if (!o) return E_POINTER;
    CHAR id[160];
    TokenId(SpkDefaultVoice(), id, sizeof(id));
    *o = CoString(id);
    return S_OK;
}
static const PVOID CatVt[] = { CaQi, CaAddRef, CaRelease, CaNoOut3, CaNoOut3, CaNoOut2, CaNoOut2, CaNoOut2, CaNoOut2, CaNoOut2, CaNoOut2,
    CaNoOut2, CaNo, CaNoOut2, CaNoOut2, CaSetId, CaGetId, CaGetDataKey, CaEnumTokens, CaSetDefault, CaGetDefault };
static HRESULT NewCategory(PVOID *Out)
{
    CATEGORY *c = W32Alloc(sizeof(CATEGORY));
    if (!c) return E_OUTOFMEMORY;
    c->Vt = CatVt;
    c->Ref = 1;
    *Out = c;
    return S_OK;
}

/* ============================================================ SAPI 5: SpFileStream (a .wav file) */
#pragma pack(push, 1)
typedef struct { WORD wFormatTag, nChannels; DWORD nSamplesPerSec, nAvgBytesPerSec; WORD nBlockAlign, wBitsPerSample, cbSize; } WAVEFORMATEX_;
#pragma pack(pop)
typedef struct { const PVOID *Vt; LONG Ref; HANDLE File; WAVEFORMATEX_ Fmt; ULONG DataBytes; BOOLEAN Bound; } FILESTREAM;
static const PVOID StreamVt[];

static VOID WavHeader(FILESTREAM *s)
{
    if (!s->File) return;
    UCHAR h[44];
    memcpy(h, "RIFF", 4); *(DWORD *)(h + 4) = 36 + s->DataBytes; memcpy(h + 8, "WAVEfmt ", 8); *(DWORD *)(h + 16) = 16;
    memcpy(h + 20, &s->Fmt, 16); memcpy(h + 36, "data", 4); *(DWORD *)(h + 40) = s->DataBytes;
    DWORD w;
    kernel32_SetFilePointer(s->File, 0, NULL, 0);
    kernel32_WriteFile(s->File, h, 44, &w, NULL);
    kernel32_SetFilePointer(s->File, 0, NULL, 2);
}
static HRESULT WINAPI FsQi(FILESTREAM *s, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ISpStream) || Same(g, &IID_ISpStreamFormat) || Same(g, &IID_IStream) || Same(g, &IID_ISequentialStream)) {
        *o = s; s->Ref++; return S_OK;
    }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI FsAddRef(FILESTREAM *s) { return (ULONG)++s->Ref; }
static HRESULT WINAPI FsClose(FILESTREAM *s)
{
    if (s->File) { WavHeader(s); kernel32_CloseHandle(s->File); s->File = NULL; }
    s->Bound = FALSE;
    return S_OK;
}
static ULONG WINAPI FsRelease(FILESTREAM *s) { LONG r = --s->Ref; if (!r) { FsClose(s); W32Free(s); } return (ULONG)r; }
static HRESULT WINAPI FsRead(FILESTREAM *s, PVOID b, ULONG n, ULONG *got) { UNUSED(s, b); UNREFERENCED_PARAMETER(n); if (got) *got = 0; return S_FALSE; }
static HRESULT WINAPI FsWrite(FILESTREAM *s, const VOID *b, ULONG n, ULONG *done)
{
    DWORD w = 0;
    if (!s->File || !kernel32_WriteFile(s->File, b, n, &w, NULL)) return E_FAIL;
    s->DataBytes += w;
    if (done) *done = w;
    return S_OK;
}
static HRESULT WINAPI FsSeek(FILESTREAM *s, LONGLONG d, DWORD o, ULONGLONG *now) { UNUSED(s); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(o); if (now) *now = s->DataBytes; return S_OK; }
static HRESULT WINAPI FsNotImpl(FILESTREAM *s) { UNUSED(s); return E_NOTIMPL; }
static HRESULT WINAPI FsGetFormat(FILESTREAM *s, GUID *Id, WAVEFORMATEX_ **Wave)
{
    if (Id) *Id = SPDFID_WaveFormatEx;
    if (Wave) {
        *Wave = ole32_CoTaskMemAlloc(sizeof(WAVEFORMATEX_));
        if (*Wave) **Wave = s->Fmt;
    }
    return S_OK;
}
static HRESULT WINAPI FsSetBase(FILESTREAM *s, PVOID a, REFGUID b, const WAVEFORMATEX_ *c) { UNUSED(s, a, b, c); return E_NOTIMPL; }
static HRESULT WINAPI FsGetBase(FILESTREAM *s, PVOID *o) { UNUSED(s); if (o) *o = NULL; return S_FALSE; }
static HRESULT WINAPI FsBind(FILESTREAM *s, LPCWSTR Name, DWORD Mode, const GUID *Fmt, const WAVEFORMATEX_ *Wave, ULONGLONG Events)
{
    UNUSED(Fmt); UNREFERENCED_PARAMETER(Events);
    FsClose(s);
    if (!Name) return E_INVALIDARG;
    if (Mode < 2) return E_NOTIMPL;                      /* reading audio files: not here */
    s->File = kernel32_CreateFileW(Name, 0x40000000, 0, NULL, Mode == 2 ? 1 : 2, 0x80, NULL);
    if (!s->File || s->File == (HANDLE)(LONG_PTR)-1) { s->File = NULL; return E_FAIL; }
    if (Wave && Wave->wFormatTag == 1 && Wave->nSamplesPerSec && (Wave->wBitsPerSample == 8 || Wave->wBitsPerSample == 16) && Wave->nChannels && Wave->nChannels <= 2)
        s->Fmt = *Wave;
    else s->Fmt = (WAVEFORMATEX_){ 1, 1, 22050, 44100, 2, 16, 0 };
    s->Fmt.cbSize = 0;
    s->DataBytes = 0;
    s->Bound = TRUE;
    WavHeader(s);
    return S_OK;
}
static const PVOID StreamVt[] = { FsQi, FsAddRef, FsRelease, FsRead, FsWrite, FsSeek, FsNotImpl, FsNotImpl, FsNotImpl, FsNotImpl,
    FsNotImpl, FsNotImpl, FsNotImpl, FsNotImpl, FsGetFormat, FsSetBase, FsGetBase, FsBind, FsClose };

/* the voice's samples into the file's format (resampled, mono or stereo, 8 or 16 bits) */
static VOID RenderTo(FILESTREAM *s, ULONG Voice, LONG Rate, ULONG Volume, PCSTR Text)
{
    ULONG sr = 0, n = SpkRender(Voice, Rate, Text, NULL, 0, &sr);
    if (!n || !sr) return;
    PSHORT in = W32Alloc(n * 2);
    if (!in) return;
    n = SpkRender(Voice, Rate, Text, in, n, &sr);
    ULONG outRate = s->Fmt.nSamplesPerSec, ch = s->Fmt.nChannels, bits = s->Fmt.wBitsPerSample;
    ULONG frames = (ULONG)((ULONGLONG)n * outRate / sr);
    PUCHAR out = W32Alloc(frames * ch * (bits / 8) + 4);
    if (out) {
        for (ULONG f = 0; f < frames; f++) {
            ULONGLONG pos = (ULONGLONG)f * sr * 256 / outRate;
            ULONG i = (ULONG)(pos >> 8), t = (ULONG)(pos & 255);
            LONG a = in[MIN(i, n - 1)], b = in[MIN(i + 1, n - 1)];
            LONG v = (a * (LONG)(256 - t) + b * (LONG)t) / 256 * (LONG)Volume / 100;
            for (ULONG c = 0; c < ch; c++) {
                if (bits == 16) ((PSHORT)out)[f * ch + c] = (SHORT)v;
                else out[f * ch + c] = (UCHAR)((v >> 8) + 128);
            }
        }
        FsWrite(s, out, frames * ch * (bits / 8), NULL);
        W32Free(out);
    }
    W32Free(in);
}

/* ============================================================ SAPI 5: SpVoice */
#pragma pack(push, 8)
typedef struct { WORD eEventId, elParamType; ULONG ulStreamNum; ULONGLONG ullAudioStreamOffset; WPARAM wParam; LPARAM lParam; } SPEVENT;
typedef struct { ULONGLONG ullEventInterest, ullQueuedInterest; ULONG ulCount; } SPEVENTSOURCEINFO;
typedef struct {
    ULONG ulCurrentStream, ulLastStreamQueued;
    HRESULT hrLastResult;
    DWORD dwRunningState;
    ULONG ulInputWordPos, ulInputWordLen, ulInputSentPos, ulInputSentLen;
    LONG lBookmarkId;
    WCHAR PhonemeId;
    int VisemeId;
    DWORD dwReserved1, dwReserved2;
} SPVOICESTATUS;
#pragma pack(pop)
enum { SPEI_START_INPUT_STREAM = 1, SPEI_END_INPUT_STREAM = 2 };
enum { SPF_ASYNC = 1, SPF_PURGEBEFORESPEAK = 2, SPF_IS_FILENAME = 4, SPF_IS_XML = 8, SPF_IS_NOT_XML = 16 };
enum { NOTIFY_NONE, NOTIFY_WINDOW, NOTIFY_CALLBACK, NOTIFY_EVENT, NOTIFY_SINK };

#define VJOBS 32
#define VEVENTS 64
typedef struct _VOICE {
    const PVOID *Vt;
    const PVOID *DispVt;                 /* IDispatch, for "SAPI.SpVoice" by name */
    LONG Ref;
    ULONG Owner, Voice, Volume;
    LONG Rate;
    FILESTREAM *Output;
    ULONG Job[VJOBS], Stream[VJOBS], Seen[VJOBS];       /* jobs not finished yet, their stream numbers, the state last reported */
    ULONG JobCount, StreamCount, CurrentStream;
    SPEVENT Events[VEVENTS];
    ULONG EventCount;
    ULONGLONG Interest, Queued;
    int Notify;
    HWND NotifyWnd; UINT NotifyMsg; WPARAM NotifyWp; LPARAM NotifyLp;
    PVOID NotifyFn;
    PVOID NotifySink;
    HANDLE NotifyEvent, DoneEvent;
    HANDLE Watcher;
    volatile BOOLEAN Quit;
    FAST_MUTEX Lock;
    ULONG SyncTimeout, Priority, Alert;
} VOICE;
static const PVOID VoiceVt[], DispVt[];

#define V_LOCK(v) ExAcquireFastMutex(&(v)->Lock)
#define V_UNLOCK(v) ExReleaseFastMutex(&(v)->Lock)

static VOID AddEvent(VOICE *v, WORD Id, ULONG Stream)
{
    if (!(v->Interest & (1ull << Id))) return;
    if (v->Queued & (1ull << Id)) {
        if (v->EventCount == VEVENTS) { memmove(v->Events, v->Events + 1, sizeof(SPEVENT) * (VEVENTS - 1)); v->EventCount--; }
        SPEVENT *e = &v->Events[v->EventCount++];
        memset(e, 0, sizeof(*e));
        e->eEventId = Id;
        e->ulStreamNum = Stream;
    }
}

static VOID Fire(VOICE *v)
{
    switch (v->Notify) {
    case NOTIFY_WINDOW: user32_PostMessageW(v->NotifyWnd, v->NotifyMsg, v->NotifyWp, v->NotifyLp); break;
    case NOTIFY_CALLBACK: ((VOID (WINAPI *)(WPARAM, LPARAM))v->NotifyFn)(v->NotifyWp, v->NotifyLp); break;
    case NOTIFY_EVENT: kernel32_SetEvent(v->NotifyEvent); break;
    case NOTIFY_SINK: if (v->NotifySink) ((HRESULT (WINAPI *)(PVOID))((*(PVOID **)v->NotifySink)[3]))(v->NotifySink); break;   /* ISpNotifySink::Notify */
    }
}

/* look at the voice's jobs: events for the ones that started or ended; TRUE when nothing's left */
static BOOLEAN Poll(VOICE *v)
{
    BOOLEAN fired = FALSE;
    V_LOCK(v);
    for (ULONG i = 0; i < v->JobCount;) {
        ULONG st = SpkState(v->Job[i]);
        if (st >= SPK_SPEAKING && v->Seen[i] < SPK_SPEAKING) { v->CurrentStream = v->Stream[i]; AddEvent(v, SPEI_START_INPUT_STREAM, v->Stream[i]); fired = TRUE; }
        if (st == SPK_DONE) {
            AddEvent(v, SPEI_END_INPUT_STREAM, v->Stream[i]);
            fired = TRUE;
            memmove(&v->Job[i], &v->Job[i + 1], (v->JobCount - i - 1) * sizeof(ULONG));
            memmove(&v->Stream[i], &v->Stream[i + 1], (v->JobCount - i - 1) * sizeof(ULONG));
            memmove(&v->Seen[i], &v->Seen[i + 1], (v->JobCount - i - 1) * sizeof(ULONG));
            v->JobCount--;
            continue;
        }
        v->Seen[i] = st;
        i++;
    }
    BOOLEAN idle = v->JobCount == 0;
    if (idle && v->DoneEvent) kernel32_SetEvent(v->DoneEvent);
    V_UNLOCK(v);
    if (fired && v->Notify) Fire(v);
    return idle;
}

static ULONG WINAPI VoRelease(VOICE *v);

/* the watcher holds a reference of its own; when the program lets go of the voice it's the last one,
   and the watcher frees the voice on its way out (nobody waits for it) */
static DWORD WINAPI Watch(VOICE *v)
{
    while (!v->Quit) { Poll(v); kernel32_Sleep(30); }
    VoRelease(v);
    return 0;
}

static VOID StartWatcher(VOICE *v)
{
    if (v->Watcher) return;
    __atomic_add_fetch(&v->Ref, 1, __ATOMIC_SEQ_CST);
    v->Watcher = kernel32_CreateThread(NULL, 0, (PVOID)Watch, v, 0, NULL);
    if (!v->Watcher) __atomic_sub_fetch(&v->Ref, 1, __ATOMIC_SEQ_CST);
}

static VOID FreeVoice(VOICE *v)
{
    SpkPurge(v->Owner);
    if (v->Watcher) kernel32_CloseHandle(v->Watcher);
    if (v->Output) FsRelease(v->Output);
    if (v->NotifyEvent) kernel32_CloseHandle(v->NotifyEvent);
    if (v->DoneEvent) kernel32_CloseHandle(v->DoneEvent);
    W32Free(v);
}

#define VOICE_OF(p) ((VOICE *)(p))
static HRESULT WINAPI VoQi(VOICE *v, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ISpVoice) || Same(g, &IID_ISpEventSource) || Same(g, &IID_ISpNotifySource)) { *o = v; v->Ref++; return S_OK; }
    if (Same(g, &IID_IDispatch)) { *o = &v->DispVt; v->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI VoAddRef(VOICE *v) { return (ULONG)__atomic_add_fetch(&v->Ref, 1, __ATOMIC_SEQ_CST); }
static ULONG WINAPI VoRelease(VOICE *v)
{
    LONG r = __atomic_sub_fetch(&v->Ref, 1, __ATOMIC_SEQ_CST);
    if (r == 1 && v->Watcher && !v->Quit) { SpkPurge(v->Owner); v->Quit = TRUE; }    /* only the watcher's is left */
    if (!r) FreeVoice(v);
    return (ULONG)(r > 1 && v->Watcher ? r - 1 : r);
}
/* ISpNotifySource */
static HRESULT WINAPI VoSetSink(VOICE *v, PVOID Sink) { v->NotifySink = Sink; v->Notify = Sink ? NOTIFY_SINK : NOTIFY_NONE; StartWatcher(v); return S_OK; }
static HRESULT WINAPI VoSetWindow(VOICE *v, HWND h, UINT m, WPARAM wp, LPARAM lp)
{
    v->NotifyWnd = h; v->NotifyMsg = m; v->NotifyWp = wp; v->NotifyLp = lp;
    v->Notify = h ? NOTIFY_WINDOW : NOTIFY_NONE;
    StartWatcher(v);
    return S_OK;
}
static HRESULT WINAPI VoSetCallback(VOICE *v, PVOID Fn, WPARAM wp, LPARAM lp)
{
    v->NotifyFn = Fn; v->NotifyWp = wp; v->NotifyLp = lp;
    v->Notify = Fn ? NOTIFY_CALLBACK : NOTIFY_NONE;
    StartWatcher(v);
    return S_OK;
}
static HRESULT WINAPI VoSetCallbackIf(VOICE *v, PVOID i, WPARAM wp, LPARAM lp) { UNUSED(i); UNREFERENCED_PARAMETER(wp); UNREFERENCED_PARAMETER(lp); UNUSED(v); return E_NOTIMPL; }
static HRESULT WINAPI VoSetEvent(VOICE *v)
{
    if (!v->NotifyEvent) v->NotifyEvent = kernel32_CreateEventW(NULL, FALSE, FALSE, NULL);
    v->Notify = NOTIFY_EVENT;
    StartWatcher(v);
    return S_OK;
}
static HRESULT WINAPI VoWaitNotify(VOICE *v, DWORD ms)
{
    if (!v->NotifyEvent) return E_FAIL;
    return kernel32_WaitForSingleObject(v->NotifyEvent, ms) == 0 ? S_OK : S_FALSE;
}
static HANDLE WINAPI VoNotifyHandle(VOICE *v) { return v->NotifyEvent; }
/* ISpEventSource */
static HRESULT WINAPI VoSetInterest(VOICE *v, ULONGLONG Interest, ULONGLONG Queued) { v->Interest = Interest; v->Queued = Queued; return S_OK; }
static HRESULT WINAPI VoGetEvents(VOICE *v, ULONG n, SPEVENT *Out, ULONG *Got)
{
    V_LOCK(v);
    ULONG k = MIN(n, v->EventCount);
    if (Out) memcpy(Out, v->Events, k * sizeof(SPEVENT));
    memmove(v->Events, v->Events + k, (v->EventCount - k) * sizeof(SPEVENT));
    v->EventCount -= k;
    V_UNLOCK(v);
    if (Got) *Got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI VoGetInfo(VOICE *v, SPEVENTSOURCEINFO *i)
{
    if (!i) return E_POINTER;
    i->ullEventInterest = v->Interest;
    i->ullQueuedInterest = v->Queued;
    i->ulCount = v->EventCount;
    return S_OK;
}
/* ISpVoice */
static HRESULT WINAPI VoSetOutput(VOICE *v, PVOID Unk, BOOL Changes)
{
    UNREFERENCED_PARAMETER(Changes);
    if (v->Output) { FsRelease(v->Output); v->Output = NULL; }
    if (Unk && *(const PVOID **)Unk == StreamVt) { v->Output = Unk; FsAddRef(v->Output); }
    return S_OK;                             /* anything else (an audio device): the speakers */
}
static HRESULT WINAPI VoGetOutputToken(VOICE *v, PVOID *o) { UNUSED(v); if (o) *o = NULL; return S_FALSE; }
static HRESULT WINAPI VoGetOutputStream(VOICE *v, PVOID *o)
{
    if (!o) return E_POINTER;
    *o = v->Output;
    if (v->Output) FsAddRef(v->Output);
    return v->Output ? S_OK : S_FALSE;
}
static HRESULT WINAPI VoPause(VOICE *v) { SpkPause(v->Owner, TRUE); return S_OK; }
static HRESULT WINAPI VoResume(VOICE *v) { SpkPause(v->Owner, FALSE); return S_OK; }
static HRESULT WINAPI VoSetVoice(VOICE *v, TOKEN *t)
{
    if (!t) { v->Voice = SpkDefaultVoice(); return S_OK; }
    if (t->Vt != TokenVt) return E_INVALIDARG;
    v->Voice = t->Voice;
    return S_OK;
}
static HRESULT WINAPI VoGetVoice(VOICE *v, TOKEN **o)
{
    if (!o) return E_POINTER;
    *o = NewToken(v->Voice, FALSE);
    return *o ? S_OK : E_OUTOFMEMORY;
}

static HRESULT Speak(VOICE *v, LPCWSTR Text, DWORD Flags, ULONG *StreamNum)
{
    if (Flags & SPF_PURGEBEFORESPEAK) {
        SpkPurge(v->Owner);
        if (!Text) return S_OK;
    }
    if (!Text) return E_INVALIDARG;
    PCHAR t;
    PWCHAR fileText = NULL;
    if (Flags & SPF_IS_FILENAME) {
        HANDLE h = kernel32_CreateFileW(Text, 0x80000000, 1, NULL, 3, 0x80, NULL);
        if (!h || h == (HANDLE)(LONG_PTR)-1) return E_INVALIDARG;
        DWORD size = kernel32_GetFileSize(h, NULL), got = 0;
        PUCHAR raw = W32Alloc(size + 2);
        if (raw) kernel32_ReadFile(h, raw, size, &got, NULL);
        kernel32_CloseHandle(h);
        if (!raw) return E_OUTOFMEMORY;
        BOOLEAN wide = got >= 2 && raw[0] == 0xFF && raw[1] == 0xFE;
        fileText = W32Alloc((got + 1) * 2);
        if (fileText) {
            ULONG n = 0;
            if (wide) for (ULONG i = 2; i + 1 < got; i += 2) fileText[n++] = raw[i] | (raw[i + 1] << 8);
            else for (ULONG i = 0; i < got; i++) fileText[n++] = raw[i];
            fileText[n] = 0;
        }
        W32Free(raw);
        if (!fileText) return E_OUTOFMEMORY;
        Text = fileText;
    }
    LPCWSTR p = Text;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
    BOOLEAN xml = (Flags & SPF_IS_XML) || (!(Flags & SPF_IS_NOT_XML) && *p == '<');
    t = Narrow(Text, wcslen(Text), xml, FALSE);
    if (fileText) W32Free(fileText);
    if (!t) return E_OUTOFMEMORY;
    ULONG stream = ++v->StreamCount;
    if (StreamNum) *StreamNum = stream;

    if (v->Output && v->Output->Bound) {             /* into a .wav file: done before Speak returns */
        AddEvent(v, SPEI_START_INPUT_STREAM, stream);
        RenderTo(v->Output, v->Voice, v->Rate, v->Volume, t);
        AddEvent(v, SPEI_END_INPUT_STREAM, stream);
        W32Free(t);
        if (v->Notify) Fire(v);
        return S_OK;
    }
    ULONG job = SpkSpeak(v->Owner, v->Voice, v->Rate, v->Volume, t);
    W32Free(t);
    if (!job) return E_FAIL;
    V_LOCK(v);
    if (v->JobCount < VJOBS) { v->Job[v->JobCount] = job; v->Stream[v->JobCount] = stream; v->Seen[v->JobCount] = 0; v->JobCount++; }
    if (v->DoneEvent) kernel32_ResetEvent(v->DoneEvent);
    V_UNLOCK(v);
    if (Flags & SPF_ASYNC) { if (v->Notify || v->Interest) StartWatcher(v); return S_OK; }
    while (!Poll(v)) kernel32_Sleep(25);               /* synchronous: until it's been said */
    return S_OK;
}
static HRESULT WINAPI VoSpeak(VOICE *v, LPCWSTR Text, DWORD Flags, ULONG *Stream) { return Speak(v, Text, Flags, Stream); }
static HRESULT WINAPI VoSpeakStream(VOICE *v, PVOID s, DWORD f, ULONG *n) { UNUSED(v, s, n); UNREFERENCED_PARAMETER(f); return E_NOTIMPL; }
static HRESULT WINAPI VoGetStatus(VOICE *v, SPVOICESTATUS *s, LPWSTR *Bookmark)
{
    BOOLEAN idle = Poll(v);
    if (s) {
        memset(s, 0, sizeof(*s));
        s->ulCurrentStream = v->CurrentStream;
        s->ulLastStreamQueued = v->StreamCount;
        s->dwRunningState = idle ? 1 : 2;               /* SPRS_DONE, SPRS_IS_SPEAKING */
    }
    if (Bookmark) *Bookmark = CoString("");
    return S_OK;
}
static HRESULT WINAPI VoSkip(VOICE *v, LPCWSTR Type, LONG n, ULONG *Done)
{
    UNUSED(Type);
    if (n > 0) SpkPurge(v->Owner);
    if (Done) *Done = n > 0 ? (ULONG)n : 0;
    return S_OK;
}
static HRESULT WINAPI VoSetPriority(VOICE *v, DWORD p) { v->Priority = p; return S_OK; }
static HRESULT WINAPI VoGetPriority(VOICE *v, DWORD *p) { if (p) *p = v->Priority; return S_OK; }
static HRESULT WINAPI VoSetAlert(VOICE *v, DWORD a) { v->Alert = a; return S_OK; }
static HRESULT WINAPI VoGetAlert(VOICE *v, DWORD *a) { if (a) *a = v->Alert; return S_OK; }
static HRESULT WINAPI VoSetRate(VOICE *v, LONG r) { v->Rate = CLAMP(r, -10, 10); return S_OK; }
static HRESULT WINAPI VoGetRate(VOICE *v, LONG *r) { if (r) *r = v->Rate; return S_OK; }
static HRESULT WINAPI VoSetVolume(VOICE *v, USHORT vol) { v->Volume = MIN(vol, 100u); return S_OK; }
static HRESULT WINAPI VoGetVolume(VOICE *v, USHORT *vol) { if (vol) *vol = (USHORT)v->Volume; return S_OK; }
static HRESULT WINAPI VoWaitUntilDone(VOICE *v, ULONG ms)
{
    for (ULONG waited = 0; !Poll(v); waited += 25) {
        if (ms != 0xFFFFFFFF && waited >= ms) return S_FALSE;
        kernel32_Sleep(25);
    }
    return S_OK;
}
static HRESULT WINAPI VoSetSyncTimeout(VOICE *v, ULONG ms) { v->SyncTimeout = ms; return S_OK; }
static HRESULT WINAPI VoGetSyncTimeout(VOICE *v, ULONG *ms) { if (ms) *ms = v->SyncTimeout; return S_OK; }
static HANDLE WINAPI VoCompleteEvent(VOICE *v)
{
    if (!v->DoneEvent) v->DoneEvent = kernel32_CreateEventW(NULL, TRUE, v->JobCount == 0, NULL);
    StartWatcher(v);
    return v->DoneEvent;
}
static HRESULT WINAPI VoIsUi(VOICE *v, LPCWSTR a, PVOID b, ULONG c, BOOL *s) { UNUSED(v, a, b); UNREFERENCED_PARAMETER(c); if (s) *s = FALSE; return S_OK; }
static HRESULT WINAPI VoDisplayUi(VOICE *v, HWND h, LPCWSTR a, LPCWSTR b, PVOID c, ULONG d) { UNUSED(v, h, a, b, c); UNREFERENCED_PARAMETER(d); return E_NOTIMPL; }
static const PVOID VoiceVt[] = { VoQi, VoAddRef, VoRelease,
    VoSetSink, VoSetWindow, VoSetCallback, VoSetCallbackIf, VoSetEvent, VoWaitNotify, VoNotifyHandle,
    VoSetInterest, VoGetEvents, VoGetInfo,
    VoSetOutput, VoGetOutputToken, VoGetOutputStream, VoPause, VoResume, VoSetVoice, VoGetVoice, VoSpeak, VoSpeakStream, VoGetStatus,
    VoSkip, VoSetPriority, VoGetPriority, VoSetAlert, VoGetAlert, VoSetRate, VoGetRate, VoSetVolume, VoGetVolume, VoWaitUntilDone,
    VoSetSyncTimeout, VoGetSyncTimeout, VoCompleteEvent, VoIsUi, VoDisplayUi };

/* ------------------------------------------------------------ IDispatch on SpVoice (late binding: VB6, scripts) */
typedef struct { WORD vt, r1, r2, r3; union { LONG lVal; SHORT iVal; LPWSTR bstrVal; ULONGLONG ll; PVOID p; } u; } VARIANT_;
typedef struct { VARIANT_ *rgvarg; LONG *rgdispidNamedArgs; UINT cArgs, cNamedArgs; } DISPPARAMS_;
enum { VT_EMPTY_ = 0, VT_I2_ = 2, VT_I4_ = 3, VT_BSTR_ = 8, VT_UI1_ = 17, VT_UI2_ = 18, VT_UI4_ = 19, VT_INT_ = 22, VT_UINT_ = 23, VT_BYREF_ = 0x4000 };
enum { DISPID_SPEAK = 1, DISPID_RATE, DISPID_VOLUME, DISPID_WAIT };
#define DISP_VOICE(d) ((VOICE *)((PUCHAR)(d) - __builtin_offsetof(VOICE, DispVt)))
static LONG VarInt(const VARIANT_ *a)
{
    switch (a->vt & ~VT_BYREF_) {
    case VT_I2_: case VT_UI2_: return a->vt & VT_BYREF_ ? *(SHORT *)a->u.p : a->u.iVal;
    case VT_UI1_: return a->vt & VT_BYREF_ ? *(UCHAR *)a->u.p : (UCHAR)a->u.lVal;
    default: return a->vt & VT_BYREF_ ? *(LONG *)a->u.p : a->u.lVal;
    }
}
static HRESULT WINAPI DiQi(PVOID d, REFGUID g, PVOID *o) { return VoQi(DISP_VOICE(d), g, o); }
static ULONG WINAPI DiAddRef(PVOID d) { return VoAddRef(DISP_VOICE(d)); }
static ULONG WINAPI DiRelease(PVOID d) { return VoRelease(DISP_VOICE(d)); }
static HRESULT WINAPI DiTypeInfoCount(PVOID d, UINT *n) { UNUSED(d); if (n) *n = 0; return S_OK; }
static HRESULT WINAPI DiTypeInfo(PVOID d, UINT i, ULONG l, PVOID *o) { UNUSED(d); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(l); if (o) *o = NULL; return E_NOTIMPL; }
static HRESULT WINAPI DiIds(PVOID d, REFGUID r, LPWSTR *Names, UINT n, ULONG l, LONG *Ids)
{
    UNUSED(d, r); UNREFERENCED_PARAMETER(l);
    static const struct { const WCHAR *Name; LONG Id; } map[] = { { L"Speak", DISPID_SPEAK }, { L"Rate", DISPID_RATE }, { L"Volume", DISPID_VOLUME },
                                                                    { L"WaitUntilDone", DISPID_WAIT } };
    HRESULT hr = S_OK;
    for (UINT i = 0; i < n; i++) {
        Ids[i] = -1;
        for (ULONG k = 0; k < ARRAYSIZE(map); k++) if (!_wcsicmp(Names[i], map[k].Name)) Ids[i] = map[k].Id;
        if (Ids[i] < 0) hr = DISP_E_UNKNOWNNAME;
    }
    return hr;
}
static HRESULT WINAPI DiInvoke(PVOID d, LONG Id, REFGUID r, ULONG l, WORD Flags, DISPPARAMS_ *P, VARIANT_ *Result, PVOID Ex, UINT *Arg)
{
    UNUSED(r, Ex, Arg); UNREFERENCED_PARAMETER(l);
    VOICE *v = DISP_VOICE(d);
    UINT n = P ? P->cArgs : 0;
    VARIANT_ *a = P ? P->rgvarg : NULL;          /* in reverse order */
    if (Result) memset(Result, 0, sizeof(*Result));
    switch (Id) {
    case DISPID_SPEAK: {
        if (!n) return E_INVALIDARG;
        VARIANT_ *text = &a[n - 1];
        LPCWSTR s = (text->vt & ~VT_BYREF_) == VT_BSTR_ ? (text->vt & VT_BYREF_ ? *(LPWSTR *)text->u.p : text->u.bstrVal) : NULL;
        DWORD flags = n > 1 ? (DWORD)VarInt(&a[n - 2]) : 0;
        ULONG stream = 0;
        HRESULT hr = Speak(v, s ? s : L"", flags, &stream);
        if (Result) { Result->vt = VT_I4_; Result->u.lVal = (LONG)stream; }
        return hr;
    }
    case DISPID_RATE: case DISPID_VOLUME:
        if ((Flags & 4) && n) { if (Id == DISPID_RATE) v->Rate = CLAMP(VarInt(&a[0]), -10, 10); else v->Volume = (ULONG)CLAMP(VarInt(&a[0]), 0, 100); return S_OK; }
        if (Result) { Result->vt = VT_I4_; Result->u.lVal = Id == DISPID_RATE ? v->Rate : (LONG)v->Volume; }
        return S_OK;
    case DISPID_WAIT: {
        HRESULT hr = VoWaitUntilDone(v, n ? (ULONG)VarInt(&a[n - 1]) : 0xFFFFFFFF);
        if (Result) { Result->vt = 11; Result->u.iVal = hr == S_OK ? -1 : 0; }   /* VT_BOOL */
        return S_OK;
    }
    }
    return DISP_E_MEMBERNOTFOUND;
}
static const PVOID DispVt[] = { DiQi, DiAddRef, DiRelease, DiTypeInfoCount, DiTypeInfo, DiIds, DiInvoke };

static VOICE *NewVoice(VOID)
{
    VOICE *v = W32Alloc(sizeof(VOICE));
    if (!v) return NULL;
    v->Vt = VoiceVt;
    v->DispVt = DispVt;
    v->Ref = 1;
    v->Owner = SpkNewOwner();
    v->Voice = SpkDefaultVoice();
    v->Rate = SpkDefaultRate();
    v->Volume = 100;
    v->Interest = v->Queued = (1ull << SPEI_START_INPUT_STREAM) | (1ull << SPEI_END_INPUT_STREAM);
    v->SyncTimeout = 10000;
    ExInitializeFastMutex(&v->Lock);
    return v;
}

/* ============================================================ SAPI 4 */
#define TTSI_NAMELEN 262
#pragma pack(push, 4)
typedef struct { WORD LanguageID; WCHAR szDialect[64]; } LANGUAGEW;
typedef struct {
    GUID gEngine;
    WCHAR szMfgName[TTSI_NAMELEN], szProductName[TTSI_NAMELEN];
    GUID gModeID;
    WCHAR szModeName[TTSI_NAMELEN];
    LANGUAGEW language;
    WCHAR szSpeaker[TTSI_NAMELEN], szStyle[TTSI_NAMELEN];
    WORD wGender, wAge;
    DWORD dwFeatures, dwInterfaces, dwEngineFeatures;
} TTSMODEINFOW;
#pragma pack(pop)
typedef struct { PVOID pData; DWORD dwSize; } SDATA;

static VOID WideCopy(PWCHAR o, PCSTR s, ULONG Max) { ULONG i = 0; for (; s[i] && i + 1 < Max; i++) o[i] = (UCHAR)s[i]; o[i] = 0; }

static VOID ModeInfo(ULONG Voice, TTSMODEINFOW *m)
{
    SPK_VOICE_INFO vi;
    SpkVoiceInfo(Voice, &vi);
    memset(m, 0, sizeof(*m));
    m->gEngine = SAPI4_ENGINE;
    WideCopy(m->szMfgName, "Apex99", TTSI_NAMELEN);
    WideCopy(m->szProductName, "Apex99 Voices (Flite)", TTSI_NAMELEN);
    m->gModeID = SAPI4_MODE0;
    m->gModeID.Data4[7] = (BYTE)Voice;
    WideCopy(m->szModeName, vi.Name, TTSI_NAMELEN);
    m->language.LanguageID = vi.Language[0] == '8' ? 0x809 : 0x409;
    WideCopy(m->language.szDialect, vi.Language[0] == '8' ? "Scottish English" : "American English", 64);
    WideCopy(m->szSpeaker, vi.Id, TTSI_NAMELEN);
    WideCopy(m->szStyle, "Normal", TTSI_NAMELEN);
    m->wGender = !strcmp(vi.Gender, "Female") ? 1 : 2;       /* GENDER_FEMALE, GENDER_MALE */
    m->wAge = 30;                                             /* TTSAGE_ADULT */
    m->dwFeatures = 2 | 4 | 8;                                /* volume, speed, pitch */
    m->dwInterfaces = 1 | 2;                                  /* ITTSCentral, ITTSAttributes */
}

/* ------------------------------------------------------------ ITTSCentralW + ITTSAttributesW */
#define SINKS 8
typedef struct _CENTRAL {
    const PVOID *Vt;
    const PVOID *AttrVt;
    LONG Ref;
    ULONG Owner, Voice, Speed, Volume;
    WORD Pitch;
    PVOID Sink[SINKS];                   /* ITTSNotifySinkW, by key - 1 */
    struct { ULONG Job; PVOID BufSink; ULONG Seen; } Text[32];
    ULONG TextCount;
    QWORD Position;
    HANDLE Watcher;
    volatile BOOLEAN Quit, Speaking;
    FAST_MUTEX Lock;
} CENTRAL;
static const PVOID CentralVt[], AttrVt[];
#define ATTR_CENTRAL(a) ((CENTRAL *)((PUCHAR)(a) - __builtin_offsetof(CENTRAL, AttrVt)))
static ULONG WINAPI CeRelease(CENTRAL *c);

static VOID CallSink(PVOID Sink, int Method, QWORD Arg, DWORD Arg2, BOOLEAN Two)
{
    PVOID *vt = *(PVOID **)Sink;
    if (Two) ((HRESULT (WINAPI *)(PVOID, QWORD, DWORD))vt[Method])(Sink, Arg, Arg2);
    else ((HRESULT (WINAPI *)(PVOID, QWORD))vt[Method])(Sink, Arg);
}

/* the notifications: AudioStart/AudioStop to the registered sinks, TextDataStarted/Done to each text's own */
static DWORD WINAPI CeWatch(CENTRAL *c)
{
    while (!c->Quit) {
        BOOLEAN any = FALSE, started = FALSE;
        ExAcquireFastMutex(&c->Lock);
        for (ULONG i = 0; i < c->TextCount;) {
            ULONG st = SpkState(c->Text[i].Job);
            PVOID sink = c->Text[i].BufSink;
            if (st >= SPK_SPEAKING && c->Text[i].Seen < SPK_SPEAKING) {
                started = TRUE;
                if (sink) CallSink(sink, 4, c->Position, 0, FALSE);           /* ITTSBufNotifySink::TextDataStarted */
            }
            if (st == SPK_DONE) {
                if (sink) { CallSink(sink, 3, c->Position, 0, TRUE); ((ULONG (WINAPI *)(PVOID))(*(PVOID **)sink)[2])(sink); }   /* TextDataDone; Release */
                memmove(&c->Text[i], &c->Text[i + 1], (c->TextCount - i - 1) * sizeof(c->Text[0]));
                c->TextCount--;
                continue;
            }
            c->Text[i].Seen = st;
            any = TRUE;
            i++;
        }
        ExReleaseFastMutex(&c->Lock);
        if (started && !c->Speaking) { c->Speaking = TRUE; for (int k = 0; k < SINKS; k++) if (c->Sink[k]) CallSink(c->Sink[k], 4, c->Position, 0, FALSE); }   /* AudioStart */
        if (!any && c->Speaking) { c->Speaking = FALSE; for (int k = 0; k < SINKS; k++) if (c->Sink[k]) CallSink(c->Sink[k], 5, c->Position, 0, FALSE); }   /* AudioStop */
        c->Position += 30 * 10000;
        kernel32_Sleep(30);
    }
    CeRelease(c);
    return 0;
}

static HRESULT WINAPI CeQi(CENTRAL *c, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ITTSCentralW)) { *o = c; c->Ref++; return S_OK; }
    if (Same(g, &IID_ITTSAttributesW)) { *o = &c->AttrVt; c->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI CeAddRef(CENTRAL *c) { return (ULONG)__atomic_add_fetch(&c->Ref, 1, __ATOMIC_SEQ_CST); }
static ULONG WINAPI CeRelease(CENTRAL *c)
{
    LONG r = __atomic_sub_fetch(&c->Ref, 1, __ATOMIC_SEQ_CST);
    if (r == 1 && c->Watcher && !c->Quit) { SpkPurge(c->Owner); c->Quit = TRUE; }    /* the watcher's is the last: it frees it */
    if (r) return (ULONG)(c->Watcher ? r - 1 : r);
    SpkPurge(c->Owner);
    for (int k = 0; k < SINKS; k++) if (c->Sink[k]) ((ULONG (WINAPI *)(PVOID))(*(PVOID **)c->Sink[k])[2])(c->Sink[k]);
    for (ULONG i = 0; i < c->TextCount; i++) if (c->Text[i].BufSink) ((ULONG (WINAPI *)(PVOID))(*(PVOID **)c->Text[i].BufSink)[2])(c->Text[i].BufSink);
    if (c->Watcher) kernel32_CloseHandle(c->Watcher);
    W32Free(c);
    return 0;
}
static VOID CeStartWatcher(CENTRAL *c)
{
    if (c->Watcher) return;
    __atomic_add_fetch(&c->Ref, 1, __ATOMIC_SEQ_CST);
    c->Watcher = kernel32_CreateThread(NULL, 0, (PVOID)CeWatch, c, 0, NULL);
    if (!c->Watcher) __atomic_sub_fetch(&c->Ref, 1, __ATOMIC_SEQ_CST);
}
static HRESULT WINAPI CeInject(CENTRAL *c, LPCWSTR Tag) { UNUSED(c, Tag); return S_OK; }
static HRESULT WINAPI CeModeGet(CENTRAL *c, TTSMODEINFOW *m) { if (!m) return E_POINTER; ModeInfo(c->Voice, m); return S_OK; }
static HRESULT WINAPI CePhoneme(CENTRAL *c, int Cs, DWORD F, SDATA In, SDATA *Out) { UNUSED(c, Out); UNREFERENCED_PARAMETER(Cs); UNREFERENCED_PARAMETER(F); UNREFERENCED_PARAMETER(In); return E_NOTIMPL; }
static HRESULT WINAPI CePosnGet(CENTRAL *c, QWORD *q) { if (q) *q = c->Position; return S_OK; }
static HRESULT WINAPI CeTextData(CENTRAL *c, int Charset, DWORD Flags, SDATA Text, PVOID Sink, GUID SinkIid)
{
    UNREFERENCED_PARAMETER(SinkIid);
    if (Charset != 0) return E_NOTIMPL;                    /* CHARSET_TEXT only */
    if (!Text.pData) return E_INVALIDARG;
    PCHAR t = Narrow(Text.pData, Text.dwSize / 2, FALSE, (Flags & 1) != 0);   /* TTSDATAFLAG_TAGGED: \tags\ */
    if (!t) return E_OUTOFMEMORY;
    /* SAPI 4's speed is words per minute (about 170 normal) and its volume a 16-bit level per channel */
    LONG wpm = c->Speed ? (LONG)c->Speed : 170;     /* 57..510 onto SAPI 5's -10..10, 170 the middle */
    LONG rate = wpm >= 170 ? MIN((wpm - 170) * 10 / 340, 10) : MAX(-(170 - wpm) * 10 / 113, -10);
    ULONG vol = (c->Volume & 0xFFFF) * 100 / 0xFFFF;
    ULONG job = SpkSpeakEx(c->Owner, c->Voice, rate, vol ? vol : 100, c->Pitch ? c->Pitch * 100 / 120 : 100, t);
    W32Free(t);
    if (!job) return E_FAIL;
    ExAcquireFastMutex(&c->Lock);
    if (c->TextCount < 32) {
        c->Text[c->TextCount].Job = job;
        c->Text[c->TextCount].Seen = 0;
        c->Text[c->TextCount].BufSink = Sink;
        if (Sink) ((ULONG (WINAPI *)(PVOID))(*(PVOID **)Sink)[1])(Sink);    /* AddRef */
        c->TextCount++;
    }
    ExReleaseFastMutex(&c->Lock);
    CeStartWatcher(c);
    return S_OK;
}
static HRESULT WINAPI CeToFileTime(CENTRAL *c, QWORD *q, PVOID ft) { UNUSED(c); if (ft && q) memcpy(ft, q, 8); return S_OK; }
static HRESULT WINAPI CeAudioPause(CENTRAL *c) { SpkPause(c->Owner, TRUE); return S_OK; }
static HRESULT WINAPI CeAudioResume(CENTRAL *c) { SpkPause(c->Owner, FALSE); return S_OK; }
static HRESULT WINAPI CeAudioReset(CENTRAL *c) { SpkPurge(c->Owner); return S_OK; }
static HRESULT WINAPI CeRegister(CENTRAL *c, PVOID Sink, GUID Iid, DWORD *Key)
{
    if (!Sink) return E_INVALIDARG;
    if (!Same(&Iid, &IID_ITTSNotifySinkW)) return E_NOINTERFACE;       /* the ANSI sink isn't here */
    for (int k = 0; k < SINKS; k++)
        if (!c->Sink[k]) {
            c->Sink[k] = Sink;
            ((ULONG (WINAPI *)(PVOID))(*(PVOID **)Sink)[1])(Sink);
            if (Key) *Key = (DWORD)k + 1;
            CeStartWatcher(c);
            return S_OK;
        }
    return E_OUTOFMEMORY;
}
static HRESULT WINAPI CeUnRegister(CENTRAL *c, DWORD Key)
{
    if (Key < 1 || Key > SINKS || !c->Sink[Key - 1]) return E_INVALIDARG;
    PVOID s = c->Sink[Key - 1];
    c->Sink[Key - 1] = NULL;
    ((ULONG (WINAPI *)(PVOID))(*(PVOID **)s)[2])(s);
    return S_OK;
}
static const PVOID CentralVt[] = { CeQi, CeAddRef, CeRelease, CeInject, CeModeGet, CePhoneme, CePosnGet, CeTextData, CeToFileTime,
    CeAudioPause, CeAudioResume, CeAudioReset, CeRegister, CeUnRegister };

static HRESULT WINAPI AtQi(PVOID a, REFGUID g, PVOID *o) { return CeQi(ATTR_CENTRAL(a), g, o); }
static ULONG WINAPI AtAddRef(PVOID a) { return CeAddRef(ATTR_CENTRAL(a)); }
static ULONG WINAPI AtRelease(PVOID a) { return CeRelease(ATTR_CENTRAL(a)); }
static HRESULT WINAPI AtPitchGet(PVOID a, WORD *p) { if (p) *p = ATTR_CENTRAL(a)->Pitch; return S_OK; }
static HRESULT WINAPI AtPitchSet(PVOID a, WORD p) { ATTR_CENTRAL(a)->Pitch = (WORD)CLAMP(p, 60, 240); return S_OK; }
static HRESULT WINAPI AtRealTimeGet(PVOID a, DWORD *r) { UNUSED(a); if (r) *r = 100; return S_OK; }
static HRESULT WINAPI AtRealTimeSet(PVOID a, DWORD r) { UNUSED(a); UNREFERENCED_PARAMETER(r); return S_OK; }
static HRESULT WINAPI AtSpeedGet(PVOID a, DWORD *s) { if (s) *s = ATTR_CENTRAL(a)->Speed; return S_OK; }
static HRESULT WINAPI AtSpeedSet(PVOID a, DWORD s) { ATTR_CENTRAL(a)->Speed = CLAMP(s, 57u, 510u); return S_OK; }
static HRESULT WINAPI AtVolumeGet(PVOID a, DWORD *v) { if (v) *v = ATTR_CENTRAL(a)->Volume; return S_OK; }
static HRESULT WINAPI AtVolumeSet(PVOID a, DWORD v) { ATTR_CENTRAL(a)->Volume = v; return S_OK; }
static const PVOID AttrVt[] = { AtQi, AtAddRef, AtRelease, AtPitchGet, AtPitchSet, AtRealTimeGet, AtRealTimeSet, AtSpeedGet, AtSpeedSet,
    AtVolumeGet, AtVolumeSet };

static CENTRAL *NewCentral(ULONG Voice)
{
    CENTRAL *c = W32Alloc(sizeof(CENTRAL));
    if (!c) return NULL;
    c->Vt = CentralVt;
    c->AttrVt = AttrVt;
    c->Ref = 1;
    c->Owner = SpkNewOwner();
    c->Voice = Voice;
    c->Speed = 170;                          /* words a minute */
    c->Pitch = 120;                          /* hertz */
    c->Volume = 0xFFFFFFFF;
    ExInitializeFastMutex(&c->Lock);
    return c;
}

/* ------------------------------------------------------------ the TTS enumerator (ITTSEnumW) */
typedef struct { const PVOID *Vt; LONG Ref; ULONG Pos; } TTSENUM;
static const PVOID TtsEnumVt[];
static HRESULT WINAPI TeQi(TTSENUM *e, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_ITTSEnumW)) { *o = e; e->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI TeAddRef(TTSENUM *e) { return (ULONG)++e->Ref; }
static ULONG WINAPI TeRelease(TTSENUM *e) { LONG r = --e->Ref; if (!r) W32Free(e); return (ULONG)r; }
static HRESULT WINAPI TeNext(TTSENUM *e, ULONG n, TTSMODEINFOW *Out, ULONG *Got)
{
    ULONG k = 0, count = SpkVoiceCount();
    while (k < n && e->Pos < count) ModeInfo(e->Pos++, &Out[k++]);
    if (Got) *Got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI TeSkip(TTSENUM *e, ULONG n) { e->Pos += n; return e->Pos < SpkVoiceCount() ? S_OK : S_FALSE; }
static HRESULT WINAPI TeReset(TTSENUM *e) { e->Pos = 0; return S_OK; }
static HRESULT WINAPI TeClone(TTSENUM *e, TTSENUM **o)
{
    TTSENUM *c = W32Alloc(sizeof(TTSENUM));
    if (!c) return E_OUTOFMEMORY;
    *c = *e;
    c->Ref = 1;
    *o = c;
    return S_OK;
}
static HRESULT WINAPI TeSelect(TTSENUM *e, GUID Mode, CENTRAL **Out, PVOID Audio)
{
    UNUSED(e, Audio);
    if (!Out) return E_POINTER;
    GUID base = SAPI4_MODE0;
    base.Data4[7] = Mode.Data4[7];
    ULONG voice = Same(&Mode, &base) && Mode.Data4[7] < SpkVoiceCount() ? Mode.Data4[7] : SpkDefaultVoice();
    *Out = NewCentral(voice);
    return *Out ? S_OK : E_OUTOFMEMORY;
}
static const PVOID TtsEnumVt[] = { TeQi, TeAddRef, TeRelease, TeNext, TeSkip, TeReset, TeClone, TeSelect };

/* the multimedia audio destination: ApexOS plays on its own sound card, so this only has to be there */
typedef struct { const PVOID *Vt; LONG Ref; DWORD Device; } AUDIODEST;
static const PVOID AudioVt[];
static HRESULT WINAPI AdQi(AUDIODEST *a, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_IAudioMultiMediaDevice)) { *o = a; a->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI AdAddRef(AUDIODEST *a) { return (ULONG)++a->Ref; }
static ULONG WINAPI AdRelease(AUDIODEST *a) { LONG r = --a->Ref; if (!r) W32Free(a); return (ULONG)r; }
static HRESULT WINAPI AdCustom(AUDIODEST *a, UINT m, SDATA d) { UNUSED(a); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(d); return E_NOTIMPL; }
static HRESULT WINAPI AdNumGet(AUDIODEST *a, DWORD *n) { if (n) *n = a->Device; return S_OK; }
static HRESULT WINAPI AdNumSet(AUDIODEST *a, DWORD n) { a->Device = n; return S_OK; }
static const PVOID AudioVt[] = { AdQi, AdAddRef, AdRelease, AdCustom, AdNumGet, AdNumSet };

/* ============================================================ CoCreateInstance's way in */
static HRESULT Hand(PVOID Obj, REFGUID Iid, PVOID *Out)
{
    if (!Obj) return E_OUTOFMEMORY;
    if (!Iid) { *Out = Obj; return S_OK; }
    HRESULT (WINAPI *qi)(PVOID, REFGUID, PVOID *) = (*(PVOID **)Obj)[0];
    ULONG (WINAPI *rel)(PVOID) = (*(PVOID **)Obj)[2];
    HRESULT hr = qi(Obj, Iid, Out);
    rel(Obj);
    return hr;
}

static HRESULT SapiCreate(REFGUID Clsid, REFGUID Iid, PVOID *Out)
{
    *Out = NULL;
    if (Same(Clsid, &CLSID_SpVoice)) return Hand(NewVoice(), Iid, Out);
    if (Same(Clsid, &CLSID_SpObjectTokenCategory)) { PVOID c; HRESULT hr = NewCategory(&c); return hr ? hr : Hand(c, Iid, Out); }
    if (Same(Clsid, &CLSID_SpObjectToken)) return Hand(NewToken(SpkDefaultVoice(), FALSE), Iid, Out);
    if (Same(Clsid, &CLSID_SpFileStream)) {
        FILESTREAM *s = W32Alloc(sizeof(FILESTREAM));
        if (s) { s->Vt = StreamVt; s->Ref = 1; }
        return Hand(s, Iid, Out);
    }
    if (Same(Clsid, &CLSID_TTSEnumerator)) {
        TTSENUM *e = W32Alloc(sizeof(TTSENUM));
        if (e) { e->Vt = TtsEnumVt; e->Ref = 1; }
        return Hand(e, Iid, Out);
    }
    if (Same(Clsid, &CLSID_MMAudioDest)) {
        AUDIODEST *a = W32Alloc(sizeof(AUDIODEST));
        if (a) { a->Vt = AudioVt; a->Ref = 1; a->Device = 0xFFFFFFFF; }
        return Hand(a, Iid, Out);
    }
    return 0x80040154;                        /* REGDB_E_CLASSNOTREG */
}

/* w32shell.c: a class ApexOS makes itself? (S_OK and the object, or REGDB_E_CLASSNOTREG) */
LONG W32SapiCreate(const VOID *Clsid, const VOID *Iid, PVOID *Out) { return SapiCreate(Clsid, Iid, Out); }

/* "SAPI.SpVoice" and friends */
BOOLEAN W32SapiProgId(LPCWSTR ProgId, VOID *Clsid)
{
    static const struct { const WCHAR *Name; const GUID *Clsid; } ids[] = {
        { L"SAPI.SpVoice", &CLSID_SpVoice }, { L"SAPI.SpVoice.1", &CLSID_SpVoice }, { L"SAPI.SpObjectTokenCategory", &CLSID_SpObjectTokenCategory },
        { L"SAPI.SpFileStream", &CLSID_SpFileStream }, { L"SAPI.SpFileStream.1", &CLSID_SpFileStream } };
    for (ULONG i = 0; ProgId && i < ARRAYSIZE(ids); i++)
        if (!_wcsicmp(ProgId, ids[i].Name)) { memcpy(Clsid, ids[i].Clsid, sizeof(GUID)); return TRUE; }
    return FALSE;
}
