/*
 * advapi.c - advapi32 for Windows programs: the registry, and the security calls programs make
 * in passing (tokens, privileges, user names) answered the way a single-user machine would.
 *
 * The registry is one tree for the whole system, kept in memory and saved to
 * C:\ApexOS\registry.dat when it changes (W32RegistryFlush, called as programs end, and a
 * delayed save after writes). HKEY_CLASSES_ROOT is HKLM\Software\Classes, as in Windows.
 */
#include "w32.h"

#define REG_FILE L"C:\\ApexOS\\registry.dat"
#define REG_MAGIC 0x31474552                /* "REG1" */

#define REG_NONE 0
#define REG_SZ 1
#define REG_EXPAND_SZ 2
#define REG_BINARY 3
#define REG_DWORD 4
#define REG_DWORD_BIG_ENDIAN 5
#define REG_LINK 6
#define REG_MULTI_SZ 7
#define REG_QWORD 11

#define HKEY_CLASSES_ROOT ((HKEY)0x80000000)
#define HKEY_CURRENT_USER ((HKEY)0x80000001)
#define HKEY_LOCAL_MACHINE ((HKEY)0x80000002)
#define HKEY_USERS ((HKEY)0x80000003)
#define HKEY_PERFORMANCE_DATA ((HKEY)0x80000004)
#define HKEY_CURRENT_CONFIG ((HKEY)0x80000005)
#define HKEY_DYN_DATA ((HKEY)0x80000006)

#define REG_OPENED_EXISTING_KEY 2
#define REG_CREATED_NEW_KEY 1

#define ERROR_KEY_DELETED 1018
#define ERROR_BADKEY 1010
#define ERROR_CANTWRITE 1013
#define ERROR_ACCESS_DENIED_ 5
#define ERROR_NOT_ALL_ASSIGNED 1300
#define ERROR_NONE_MAPPED 1332
#define ERROR_NO_TOKEN 1008
#define ERROR_UNSUPPORTED_TYPE 1630

typedef struct _REGVAL {
    struct _REGVAL *Next;
    PWCHAR Name;                            /* "" = the key's default value */
    DWORD Type;
    ULONG Size;
    PUCHAR Data;
} REGVAL;

typedef struct _REGKEY {
    struct _REGKEY *Parent, *Child, *Next;
    PWCHAR Name;
    REGVAL *Values;
    LONG Refs;                              /* open handles */
    BOOLEAN Deleted;
    FILETIME Time;
} REGKEY;

typedef struct {
    ULONG Magic;
    REGKEY *Key;
} REGHANDLE;
#define HANDLE_MAGIC 0x4B474552             /* "REGK" */

static REGKEY *Root;                        /* children: HKLM, HKU, HKCU */
static REGKEY *Hklm, *Hku, *Hkcu, *Hkcr, *Hkcc;
static FAST_MUTEX Lock;
static BOOLEAN RegReady, Dirty;
static ULONG DirtyTick;

static PVOID RAlloc(ULONG n) { return ExAllocatePoolZero(NonPagedPool, n ? n : 1, 'geRW'); }
static VOID RFree(PVOID p) { if (p) ExFreePoolWithTag(p, 'geRW'); }
static PWCHAR RDup(LPCWSTR s, ULONG n)
{
    PWCHAR d = RAlloc((n + 1) * 2);
    if (d) { memcpy(d, s, n * 2); d[n] = 0; }
    return d;
}

static VOID Touch(REGKEY *k)
{
    LARGE_INTEGER t;
    KeQuerySystemTime(&t);
    W32FileTimeFromNt(t, &k->Time);
    Dirty = TRUE;
    DirtyTick = KeQueryTickCount();
}

static REGKEY *FindChild(REGKEY *k, LPCWSTR Name, ULONG n)
{
    for (REGKEY *c = k->Child; c; c = c->Next)
        if (!c->Deleted && wcslen(c->Name) == n && !_wcsnicmp(c->Name, Name, n)) return c;
    return NULL;
}

static REGKEY *AddChild(REGKEY *k, LPCWSTR Name, ULONG n)
{
    REGKEY *c = RAlloc(sizeof(REGKEY));
    if (!c) return NULL;
    c->Name = RDup(Name, n);
    if (!c->Name) { RFree(c); return NULL; }
    c->Parent = k;
    /* sorted, so enumeration comes out in order like Windows' */
    REGKEY **pp = &k->Child;
    while (*pp && _wcsicmp((*pp)->Name, c->Name) < 0) pp = &(*pp)->Next;
    c->Next = *pp;
    *pp = c;
    Touch(c);
    return c;
}

/* "Software\Foo\Bar" below k; Create makes the missing ones */
static REGKEY *Walk(REGKEY *k, LPCWSTR Path, BOOLEAN Create, BOOLEAN *Created)
{
    if (Created) *Created = FALSE;
    if (!Path) return k;
    while (k && *Path) {
        while (*Path == L'\\') Path++;
        if (!*Path) break;
        LPCWSTR e = Path;
        while (*e && *e != L'\\') e++;
        ULONG n = (ULONG)(e - Path);
        REGKEY *c = FindChild(k, Path, n);
        if (!c && Create) { c = AddChild(k, Path, n); if (c && Created) *Created = TRUE; }
        k = c;
        Path = e;
    }
    return k;
}

static REGVAL *FindValue(REGKEY *k, LPCWSTR Name)
{
    if (!Name) Name = L"";
    for (REGVAL *v = k->Values; v; v = v->Next) if (!_wcsicmp(v->Name, Name)) return v;
    return NULL;
}

static LONG SetValue(REGKEY *k, LPCWSTR Name, DWORD Type, const VOID *Data, ULONG Size)
{
    if (!Name) Name = L"";
    REGVAL *v = FindValue(k, Name);
    PUCHAR copy = RAlloc(Size);
    if (!copy) return ERROR_NOT_ENOUGH_MEMORY;
    if (Size && Data) memcpy(copy, Data, Size);
    if (!v) {
        v = RAlloc(sizeof(REGVAL));
        if (!v) { RFree(copy); return ERROR_NOT_ENOUGH_MEMORY; }
        v->Name = RDup(Name, wcslen(Name));
        REGVAL **pp = &k->Values;
        while (*pp) pp = &(*pp)->Next;
        *pp = v;
    } else RFree(v->Data);
    v->Type = Type;
    v->Size = Size;
    v->Data = copy;
    Touch(k);
    return ERROR_SUCCESS;
}

static VOID FreeKey(REGKEY *k)
{
    while (k->Child) { REGKEY *c = k->Child; k->Child = c->Next; FreeKey(c); }
    while (k->Values) { REGVAL *v = k->Values; k->Values = v->Next; RFree(v->Name); RFree(v->Data); RFree(v); }
    if (k->Refs) { k->Deleted = TRUE; k->Parent = NULL; return; }   /* the handle keeps it */
    RFree(k->Name);
    RFree(k);
}

static VOID Unlink(REGKEY *k)
{
    if (!k->Parent) return;
    REGKEY **pp = &k->Parent->Child;
    while (*pp && *pp != k) pp = &(*pp)->Next;
    if (*pp) *pp = k->Next;
    Touch(k->Parent);
    k->Next = NULL;
}

/* ------------------------------------------------------------ saving and loading */
typedef struct { PUCHAR Buf; ULONG Len, Max; } SAVEBUF;
static VOID Put(SAVEBUF *b, const VOID *p, ULONG n)
{
    if (b->Len + n > b->Max) {
        ULONG m = MAX(b->Max * 2, b->Len + n + 4096);
        PUCHAR nb = RAlloc(m);
        if (!nb) return;
        if (b->Buf) { memcpy(nb, b->Buf, b->Len); RFree(b->Buf); }
        b->Buf = nb;
        b->Max = m;
    }
    memcpy(b->Buf + b->Len, p, n);
    b->Len += n;
}
static VOID PutU(SAVEBUF *b, ULONG v) { Put(b, &v, 4); }
static VOID PutS(SAVEBUF *b, LPCWSTR s) { ULONG n = wcslen(s); PutU(b, n); Put(b, s, n * 2); }

/* K name values... children... E */
static VOID SaveKey(SAVEBUF *b, REGKEY *k)
{
    PutU(b, 'K');
    PutS(b, k->Name);
    Put(b, &k->Time, sizeof(FILETIME));
    for (REGVAL *v = k->Values; v; v = v->Next) {
        PutU(b, 'V');
        PutS(b, v->Name);
        PutU(b, v->Type);
        PutU(b, v->Size);
        Put(b, v->Data, v->Size);
    }
    for (REGKEY *c = k->Child; c; c = c->Next) if (!c->Deleted) SaveKey(b, c);
    PutU(b, 'E');
}

typedef struct { PUCHAR P, End; BOOLEAN Bad; } LOADBUF;
static ULONG GetU(LOADBUF *l) { if (l->P + 4 > l->End) { l->Bad = TRUE; return 0; } ULONG v; memcpy(&v, l->P, 4); l->P += 4; return v; }
static PWCHAR GetS(LOADBUF *l, ULONG *Len)
{
    ULONG n = GetU(l);
    if (l->Bad || n > 32768 || l->P + n * 2 > l->End) { l->Bad = TRUE; return NULL; }
    PWCHAR s = RDup((PWCHAR)l->P, n);
    l->P += n * 2;
    if (Len) *Len = n;
    return s;
}

static VOID LoadInto(LOADBUF *l, REGKEY *k, int Depth)
{
    while (!l->Bad) {
        ULONG tag = GetU(l);
        if (tag == 'E' || l->Bad) return;
        if (tag == 'V') {
            PWCHAR name = GetS(l, NULL);
            ULONG type = GetU(l), size = GetU(l);
            if (l->Bad || l->P + size > l->End) { l->Bad = TRUE; RFree(name); return; }
            SetValue(k, name ? name : L"", type, l->P, size);
            l->P += size;
            RFree(name);
        } else if (tag == 'K') {
            ULONG n;
            PWCHAR name = GetS(l, &n);
            if (!name || l->P + sizeof(FILETIME) > l->End || Depth > 64) { l->Bad = TRUE; RFree(name); return; }
            REGKEY *c = FindChild(k, name, n);
            if (!c) c = AddChild(k, name, n);
            RFree(name);
            if (!c) { l->Bad = TRUE; return; }
            memcpy(&c->Time, l->P, sizeof(FILETIME));
            l->P += sizeof(FILETIME);
            LoadInto(l, c, Depth + 1);
        } else { l->Bad = TRUE; return; }
    }
}

VOID W32RegistryFlush(VOID)
{
    if (!RegReady || !Dirty) return;
    SAVEBUF b = { 0 };
    ExAcquireFastMutex(&Lock);
    PutU(&b, REG_MAGIC);
    for (REGKEY *c = Root->Child; c; c = c->Next) SaveKey(&b, c);
    PutU(&b, 'E');
    Dirty = FALSE;
    ExReleaseFastMutex(&Lock);
    if (b.Buf) {
        if (!NT_SUCCESS(IoWriteWholeFile(REG_FILE, b.Buf, b.Len))) Dirty = TRUE;
        RFree(b.Buf);
    }
}

/* writes are saved a few seconds later, so a crash doesn't lose them */
VOID W32RegistryTick(VOID)
{
    if (RegReady && Dirty && KeQueryTickCount() - DirtyTick > 3000) W32RegistryFlush();
}

static VOID SetSz(REGKEY *k, LPCWSTR Name, LPCWSTR Val) { SetValue(k, Name, REG_SZ, Val, (wcslen(Val) + 1) * 2); }
static VOID SetDw(REGKEY *k, LPCWSTR Name, DWORD v) { SetValue(k, Name, REG_DWORD, &v, 4); }

/* what a fresh Windows XP-era machine has that programs look for */
static VOID Defaults(VOID)
{
    REGKEY *cv = Walk(Hklm, L"Software\\Microsoft\\Windows\\CurrentVersion", TRUE, NULL);
    if (cv && !FindValue(cv, L"ProgramFilesDir")) {
        SetSz(cv, L"ProgramFilesDir", L"C:\\Program Files");
        SetSz(cv, L"CommonFilesDir", L"C:\\Program Files\\Common Files");
        SetSz(cv, L"ProductName", L"Apex99");
        SetSz(cv, L"Version", L"Apex99");
        SetSz(cv, L"VersionNumber", L"5.1");
        SetSz(cv, L"SystemRoot", L"C:\\ApexOS");
        SetSz(cv, L"MediaPath", L"C:\\ApexOS\\Media");
        SetSz(cv, L"DevicePath", L"C:\\ApexOS\\Inf");
    }
    REGKEY *nt = Walk(Hklm, L"Software\\Microsoft\\Windows NT\\CurrentVersion", TRUE, NULL);
    if (nt && !FindValue(nt, L"ProductName")) {
        SetSz(nt, L"ProductName", L"Apex99");
        SetSz(nt, L"CurrentVersion", L"5.1");
        SetSz(nt, L"CurrentBuildNumber", L"2600");
        SetSz(nt, L"CSDVersion", L"Service Pack 3");
        SetSz(nt, L"SystemRoot", L"C:\\ApexOS");
        SetSz(nt, L"RegisteredOwner", L"Apex99 User");
        SetSz(nt, L"RegisteredOrganization", L"");
        SetSz(nt, L"CurrentType", L"Uniprocessor Free");
    }
    Walk(Hklm, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", TRUE, NULL);
    Walk(Hklm, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", TRUE, NULL);
    Walk(Hklm, L"Software\\Microsoft\\Windows\\CurrentVersion\\App Paths", TRUE, NULL);
    Walk(Hklm, L"Software\\Classes", TRUE, NULL);
    REGKEY *cpu = Walk(Hklm, L"Hardware\\Description\\System\\CentralProcessor\\0", TRUE, NULL);
    if (cpu && !FindValue(cpu, L"~MHz")) {
        SetDw(cpu, L"~MHz", 1000);
        SetSz(cpu, L"ProcessorNameString", L"x86 processor");
        SetSz(cpu, L"VendorIdentifier", L"GenuineIntel");
        SetSz(cpu, L"Identifier", L"x86 Family 6 Model 8 Stepping 3");
    }
    Walk(Hklm, L"System\\CurrentControlSet\\Control", TRUE, NULL);
    REGKEY *sf = Walk(Hkcu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Shell Folders", TRUE, NULL);
    if (sf && !FindValue(sf, L"Desktop")) {
        WCHAR u[64], p[160];
        RtlAnsiToUnicode(u, ARRAYSIZE(u), ShUserName[0] ? ShUserName : "User");
        W32Swprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\Desktop", u); SetSz(sf, L"Desktop", p);
        W32Swprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\Documents", u); SetSz(sf, L"Personal", p);
        W32Swprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\AppData", u); SetSz(sf, L"AppData", p);
        W32Swprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\Music", u); SetSz(sf, L"My Music", p);
        W32Swprintf(p, ARRAYSIZE(p), L"C:\\Users\\%s\\Pictures", u); SetSz(sf, L"My Pictures", p);
    }
    Walk(Hkcu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Run", TRUE, NULL);
    Walk(Hkcu, L"Control Panel\\Desktop", TRUE, NULL);
    REGKEY *intl = Walk(Hkcu, L"Control Panel\\International", TRUE, NULL);
    if (intl && !FindValue(intl, L"Locale")) {
        SetSz(intl, L"Locale", L"00000409");
        SetSz(intl, L"sDecimal", L".");
        SetSz(intl, L"sThousand", L",");
        SetSz(intl, L"sShortDate", L"M/d/yyyy");
        SetSz(intl, L"sTimeFormat", L"h:mm:ss tt");
    }
    Walk(Hkcu, L"Environment", TRUE, NULL);
}

static VOID Init(VOID)
{
    if (RegReady) return;
    ULONG f = KiDisableInterrupts();
    static BOOLEAN started;
    BOOLEAN first = !started;
    started = TRUE;
    KiRestoreInterrupts(f);
    if (!first) { while (!RegReady) KeYieldExecution(); return; }
    ExInitializeFastMutex(&Lock);
    Root = RAlloc(sizeof(REGKEY));
    Root->Name = RDup(L"", 0);
    Hklm = AddChild(Root, L"HKEY_LOCAL_MACHINE", 18);
    Hku = AddChild(Root, L"HKEY_USERS", 10);
    Hkcu = AddChild(Root, L"HKEY_CURRENT_USER", 17);
    PVOID data;
    ULONG size;
    if (NT_SUCCESS(IoReadWholeFile(REG_FILE, &data, &size))) {
        LOADBUF l = { data, (PUCHAR)data + size, FALSE };
        if (GetU(&l) == REG_MAGIC) {
            while (!l.Bad && l.P < l.End) {
                ULONG tag = GetU(&l);
                if (tag != 'K') break;
                ULONG n;
                PWCHAR name = GetS(&l, &n);
                if (!name || l.P + sizeof(FILETIME) > l.End) { RFree(name); break; }
                l.P += sizeof(FILETIME);
                REGKEY *k = FindChild(Root, name, n);
                RFree(name);
                if (!k) { l.Bad = TRUE; break; }
                LoadInto(&l, k, 0);
            }
            if (l.Bad) DbgPrint("W32: registry.dat is damaged; kept what could be read\n");
        }
        ExFreePool(data);
    }
    Hkcr = Walk(Hklm, L"Software\\Classes", TRUE, NULL);
    Hkcc = Walk(Hklm, L"System\\CurrentControlSet\\Hardware Profiles\\Current", TRUE, NULL);
    Walk(Hku, L".DEFAULT", TRUE, NULL);
    Defaults();
    RegReady = TRUE;
}

/* ------------------------------------------------------------ handles */
static REGKEY *KeyOf(HKEY h, LONG *Err)
{
    Init();
    *Err = ERROR_SUCCESS;
    switch ((ULONG)h) {
    case 0x80000000: return Hkcr;
    case 0x80000001: return Hkcu;
    case 0x80000002: return Hklm;
    case 0x80000003: return Hku;
    case 0x80000005: return Hkcc;
    }
    REGHANDLE *r = (REGHANDLE *)h;
    if (!r || (ULONG)r < 0x80000000u || ((ULONG)r & 3) || r->Magic != HANDLE_MAGIC) { *Err = ERROR_INVALID_HANDLE; return NULL; }
    if (r->Key->Deleted) { *Err = ERROR_KEY_DELETED; return NULL; }
    return r->Key;
}

static HKEY NewHandle(REGKEY *k)
{
    REGHANDLE *r = RAlloc(sizeof(REGHANDLE));
    if (!r) return NULL;
    r->Magic = HANDLE_MAGIC;
    r->Key = k;
    k->Refs++;
    return (HKEY)r;
}


static PWCHAR WideOf(LPCSTR s) { return s ? W32DupAtoW(s) : NULL; }

/* ------------------------------------------------------------ open, create, close, delete */
LONG WINAPI advapi32_RegOpenKeyExW(HKEY h, LPCWSTR Sub, DWORD Opts, DWORD Sam, HKEY *Out)
{
    UNREFERENCED_PARAMETER(Opts); UNREFERENCED_PARAMETER(Sam);
    if (!Out) return ERROR_INVALID_PARAMETER;
    *Out = NULL;
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    REGKEY *t = Walk(k, Sub, FALSE, NULL);
    HKEY r = t ? NewHandle(t) : NULL;
    ExReleaseFastMutex(&Lock);
    if (!t) return ERROR_FILE_NOT_FOUND;
    *Out = r;
    return r ? ERROR_SUCCESS : ERROR_NOT_ENOUGH_MEMORY;
}
LONG WINAPI advapi32_RegOpenKeyExA(HKEY h, LPCSTR Sub, DWORD Opts, DWORD Sam, HKEY *Out)
{
    PWCHAR w = WideOf(Sub);
    LONG r = advapi32_RegOpenKeyExW(h, w, Opts, Sam, Out);
    W32Free(w);
    return r;
}
LONG WINAPI advapi32_RegOpenKeyW(HKEY h, LPCWSTR Sub, HKEY *Out)
{
    if (!Sub || !*Sub) {
        /* the same key, as a handle of its own */
        if (!Out) return ERROR_INVALID_PARAMETER;
        return advapi32_RegOpenKeyExW(h, NULL, 0, 0, Out);
    }
    return advapi32_RegOpenKeyExW(h, Sub, 0, 0, Out);
}
LONG WINAPI advapi32_RegOpenKeyA(HKEY h, LPCSTR Sub, HKEY *Out) { return advapi32_RegOpenKeyExA(h, Sub, 0, 0, Out); }
LONG WINAPI advapi32_RegOpenCurrentUser(DWORD Sam, HKEY *Out) { UNREFERENCED_PARAMETER(Sam); if (Out) *Out = HKEY_CURRENT_USER; return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegOpenUserClassesRoot(HANDLE t, DWORD o, DWORD s, HKEY *Out) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(s); if (Out) *Out = HKEY_CLASSES_ROOT; return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegConnectRegistryW(LPCWSTR m, HKEY h, HKEY *Out) { if (m && *m) return 53; if (Out) *Out = h; return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegConnectRegistryA(LPCSTR m, HKEY h, HKEY *Out) { if (m && *m) return 53; if (Out) *Out = h; return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegOverridePredefKey(HKEY a, HKEY b) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(b); return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegDisablePredefinedCache(VOID) { return ERROR_SUCCESS; }

LONG WINAPI advapi32_RegCreateKeyExW(HKEY h, LPCWSTR Sub, DWORD Res, LPWSTR Class, DWORD Opts, DWORD Sam, PVOID Sa, HKEY *Out, LPDWORD Disp)
{
    UNREFERENCED_PARAMETER(Res); UNREFERENCED_PARAMETER(Class); UNREFERENCED_PARAMETER(Opts);
    UNREFERENCED_PARAMETER(Sam); UNREFERENCED_PARAMETER(Sa);
    if (!Out) return ERROR_INVALID_PARAMETER;
    *Out = NULL;
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    if (k == Root) return ERROR_ACCESS_DENIED_;
    BOOLEAN created;
    ExAcquireFastMutex(&Lock);
    REGKEY *t = Walk(k, Sub, TRUE, &created);
    HKEY r = t ? NewHandle(t) : NULL;
    ExReleaseFastMutex(&Lock);
    if (!r) return ERROR_NOT_ENOUGH_MEMORY;
    if (Disp) *Disp = created ? REG_CREATED_NEW_KEY : REG_OPENED_EXISTING_KEY;
    *Out = r;
    return ERROR_SUCCESS;
}
LONG WINAPI advapi32_RegCreateKeyExA(HKEY h, LPCSTR Sub, DWORD Res, LPSTR Class, DWORD Opts, DWORD Sam, PVOID Sa, HKEY *Out, LPDWORD Disp)
{
    UNREFERENCED_PARAMETER(Class);
    PWCHAR w = WideOf(Sub);
    LONG r = advapi32_RegCreateKeyExW(h, w, Res, NULL, Opts, Sam, Sa, Out, Disp);
    W32Free(w);
    return r;
}
LONG WINAPI advapi32_RegCreateKeyW(HKEY h, LPCWSTR Sub, HKEY *Out) { return advapi32_RegCreateKeyExW(h, Sub, 0, NULL, 0, 0, NULL, Out, NULL); }
LONG WINAPI advapi32_RegCreateKeyA(HKEY h, LPCSTR Sub, HKEY *Out) { return advapi32_RegCreateKeyExA(h, Sub, 0, NULL, 0, 0, NULL, Out, NULL); }

LONG WINAPI advapi32_RegCloseKey(HKEY h)
{
    if ((ULONG)h >= 0x80000000u && (ULONG)h <= 0x80000006u) return ERROR_SUCCESS;
    REGHANDLE *r = (REGHANDLE *)h;
    if (!r || ((ULONG)r & 3) || r->Magic != HANDLE_MAGIC) return ERROR_INVALID_HANDLE;
    ExAcquireFastMutex(&Lock);
    r->Magic = 0;
    REGKEY *k = r->Key;
    if (--k->Refs <= 0 && k->Deleted) { RFree(k->Name); RFree(k); }
    ExReleaseFastMutex(&Lock);
    RFree(r);
    return ERROR_SUCCESS;
}

static LONG DeleteKeyW(HKEY h, LPCWSTR Sub, BOOLEAN Tree)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    REGKEY *t = Walk(k, Sub, FALSE, NULL);
    if (!t) { ExReleaseFastMutex(&Lock); return ERROR_FILE_NOT_FOUND; }
    if (t == Hklm || t == Hkcu || t == Hku || t == Hkcr || t == Root) { ExReleaseFastMutex(&Lock); return ERROR_ACCESS_DENIED_; }
    if (!Tree && t->Child) { ExReleaseFastMutex(&Lock); return ERROR_ACCESS_DENIED_; }
    if (Tree && (!Sub || !*Sub)) {
        /* RegDeleteTree(h, NULL): everything under h, h itself stays */
        while (t->Child) { REGKEY *c = t->Child; t->Child = c->Next; FreeKey(c); }
        while (t->Values) { REGVAL *v = t->Values; t->Values = v->Next; RFree(v->Name); RFree(v->Data); RFree(v); }
        Touch(t);
    } else {
        Unlink(t);
        FreeKey(t);
    }
    ExReleaseFastMutex(&Lock);
    return ERROR_SUCCESS;
}
LONG WINAPI advapi32_RegDeleteKeyW(HKEY h, LPCWSTR Sub) { if (!Sub || !*Sub) return ERROR_BADKEY; return DeleteKeyW(h, Sub, FALSE); }
LONG WINAPI advapi32_RegDeleteKeyA(HKEY h, LPCSTR Sub) { PWCHAR w = WideOf(Sub); LONG r = advapi32_RegDeleteKeyW(h, w); W32Free(w); return r; }
LONG WINAPI advapi32_RegDeleteKeyExW(HKEY h, LPCWSTR Sub, DWORD Sam, DWORD Res) { UNREFERENCED_PARAMETER(Sam); UNREFERENCED_PARAMETER(Res); return advapi32_RegDeleteKeyW(h, Sub); }
LONG WINAPI advapi32_RegDeleteKeyExA(HKEY h, LPCSTR Sub, DWORD Sam, DWORD Res) { UNREFERENCED_PARAMETER(Sam); UNREFERENCED_PARAMETER(Res); return advapi32_RegDeleteKeyA(h, Sub); }
LONG WINAPI advapi32_RegDeleteTreeW(HKEY h, LPCWSTR Sub) { return DeleteKeyW(h, Sub, TRUE); }
LONG WINAPI advapi32_RegDeleteTreeA(HKEY h, LPCSTR Sub) { PWCHAR w = WideOf(Sub); LONG r = DeleteKeyW(h, w, TRUE); W32Free(w); return r; }

LONG WINAPI advapi32_RegDeleteValueW(HKEY h, LPCWSTR Name)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    if (!Name) Name = L"";
    ExAcquireFastMutex(&Lock);
    REGVAL **pp = &k->Values;
    while (*pp && _wcsicmp((*pp)->Name, Name)) pp = &(*pp)->Next;
    REGVAL *v = *pp;
    if (v) { *pp = v->Next; RFree(v->Name); RFree(v->Data); RFree(v); Touch(k); }
    ExReleaseFastMutex(&Lock);
    return v ? ERROR_SUCCESS : ERROR_FILE_NOT_FOUND;
}
LONG WINAPI advapi32_RegDeleteValueA(HKEY h, LPCSTR Name) { PWCHAR w = WideOf(Name); LONG r = advapi32_RegDeleteValueW(h, w ? w : L""); W32Free(w); return r; }
LONG WINAPI advapi32_RegDeleteKeyValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name)
{
    HKEY k;
    LONG r = advapi32_RegOpenKeyExW(h, Sub, 0, 0, &k);
    if (r) return r;
    r = advapi32_RegDeleteValueW(k, Name);
    advapi32_RegCloseKey(k);
    return r;
}

/* ------------------------------------------------------------ values */
static BOOLEAN IsText(DWORD t) { return t == REG_SZ || t == REG_EXPAND_SZ || t == REG_MULTI_SZ; }

/* a value's data the way the caller sees it: wide as stored, or converted for the A calls */
static LONG GiveData(REGVAL *v, BOOLEAN Ansi, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    if (Type) *Type = v->Type;
    if (!Ansi || !IsText(v->Type)) {
        if (!Size) return Data ? ERROR_INVALID_PARAMETER : ERROR_SUCCESS;
        ULONG have = *Size;
        *Size = v->Size;
        if (!Data) return ERROR_SUCCESS;
        if (have < v->Size) return ERROR_MORE_DATA;
        memcpy(Data, v->Data, v->Size);
        return ERROR_SUCCESS;
    }
    /* wide text to ANSI: the count is in bytes of the converted text */
    ULONG chars = v->Size / 2;
    CHAR stack[512];
    PCHAR tmp = chars * 2 + 2 <= sizeof(stack) ? stack : W32Alloc(chars * 2 + 2);
    if (!tmp) return ERROR_NOT_ENOUGH_MEMORY;
    ULONG n = chars ? W32WtoA(tmp, chars * 2 + 2, (LPCWSTR)v->Data, chars) : 0;
    /* stored without a NUL (written that way by a program): give one anyway when there's room */
    LONG r = ERROR_SUCCESS;
    if (Size) {
        ULONG have = *Size;
        *Size = n;
        if (Data) {
            if (have < n) r = ERROR_MORE_DATA;
            else { memcpy(Data, tmp, n); if (n < have && (!n || tmp[n - 1])) Data[n] = 0; }
        }
    } else if (Data) r = ERROR_INVALID_PARAMETER;
    if (tmp != stack) W32Free(tmp);
    return r;
}

static LONG QueryValue(HKEY h, LPCWSTR Name, BOOLEAN Ansi, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    REGVAL *v = FindValue(k, Name);
    LONG r;
    if (!v) {
        /* an unset default value reads as an empty string in RegQueryValue */
        r = ERROR_FILE_NOT_FOUND;
    } else r = GiveData(v, Ansi, Type, Data, Size);
    ExReleaseFastMutex(&Lock);
    return r;
}

LONG WINAPI advapi32_RegQueryValueExW(HKEY h, LPCWSTR Name, LPDWORD Res, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    return QueryValue(h, Name, FALSE, Type, Data, Size);
}
LONG WINAPI advapi32_RegQueryValueExA(HKEY h, LPCSTR Name, LPDWORD Res, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    PWCHAR w = WideOf(Name);
    LONG r = QueryValue(h, w, TRUE, Type, Data, Size);
    W32Free(w);
    return r;
}

static VOID Store(REGKEY *k, LPCWSTR Name, DWORD Type, const BYTE *Data, DWORD Size, BOOLEAN Ansi)
{
    if (Ansi && IsText(Type) && Data) {
        /* ANSI text becomes wide; counted by bytes, with whatever NULs the caller put in */
        PWCHAR w = W32Alloc(Size * 2 + 4);
        if (!w) return;
        ULONG n = Size ? W32AtoW(w, Size + 1, (LPCSTR)Data, Size) : 0;
        SetValue(k, Name, Type, w, n * 2);
        W32Free(w);
    } else SetValue(k, Name, Type, Data, Size);
}

LONG WINAPI advapi32_RegSetValueExW(HKEY h, LPCWSTR Name, DWORD Res, DWORD Type, const BYTE *Data, DWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    if (!Data && Size) return ERROR_NOACCESS;
    ExAcquireFastMutex(&Lock);
    Store(k, Name, Type, Data, Size, FALSE);
    ExReleaseFastMutex(&Lock);
    return ERROR_SUCCESS;
}
LONG WINAPI advapi32_RegSetValueExA(HKEY h, LPCSTR Name, DWORD Res, DWORD Type, const BYTE *Data, DWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    if (!Data && Size) return ERROR_NOACCESS;
    PWCHAR w = WideOf(Name);
    ExAcquireFastMutex(&Lock);
    Store(k, w ? w : L"", Type, Data, Size, TRUE);
    ExReleaseFastMutex(&Lock);
    W32Free(w);
    return ERROR_SUCCESS;
}

/* the old calls: the default value of a subkey, always text */
LONG WINAPI advapi32_RegSetValueW(HKEY h, LPCWSTR Sub, DWORD Type, LPCWSTR Data, DWORD Len)
{
    UNREFERENCED_PARAMETER(Len);
    if (Type != REG_SZ || !Data) return ERROR_INVALID_PARAMETER;
    HKEY k;
    LONG r = advapi32_RegCreateKeyW(h, Sub, &k);
    if (r) return r;
    r = advapi32_RegSetValueExW(k, NULL, 0, REG_SZ, (const BYTE *)Data, (wcslen(Data) + 1) * 2);
    advapi32_RegCloseKey(k);
    return r;
}
LONG WINAPI advapi32_RegSetValueA(HKEY h, LPCSTR Sub, DWORD Type, LPCSTR Data, DWORD Len)
{
    UNREFERENCED_PARAMETER(Len);
    if (Type != REG_SZ || !Data) return ERROR_INVALID_PARAMETER;
    HKEY k;
    LONG r = advapi32_RegCreateKeyA(h, Sub, &k);
    if (r) return r;
    r = advapi32_RegSetValueExA(k, NULL, 0, REG_SZ, (const BYTE *)Data, strlen(Data) + 1);
    advapi32_RegCloseKey(k);
    return r;
}
static LONG QueryOld(HKEY h, LPCWSTR Sub, BOOLEAN Ansi, PVOID Data, PLONG Size)
{
    HKEY k;
    LONG r = advapi32_RegOpenKeyExW(h, Sub, 0, 0, &k);
    if (r) return r;
    DWORD sz = Size ? (DWORD)*Size : 0;
    r = QueryValue(k, L"", Ansi, NULL, Data, Size ? &sz : NULL);
    if (r == ERROR_FILE_NOT_FOUND) {
        /* no default value: an empty string */
        r = ERROR_SUCCESS;
        sz = Ansi ? 1 : 2;
        if (Data && Size && *Size >= (LONG)sz) { if (Ansi) *(PCHAR)Data = 0; else *(PWCHAR)Data = 0; }
        else if (Data && Size) r = ERROR_MORE_DATA;
    }
    if (Size) *Size = (LONG)sz;
    advapi32_RegCloseKey(k);
    return r;
}
LONG WINAPI advapi32_RegQueryValueW(HKEY h, LPCWSTR Sub, LPWSTR Data, PLONG Size) { return QueryOld(h, Sub, FALSE, Data, Size); }
LONG WINAPI advapi32_RegQueryValueA(HKEY h, LPCSTR Sub, LPSTR Data, PLONG Size)
{
    PWCHAR w = WideOf(Sub);
    LONG r = QueryOld(h, w, TRUE, Data, Size);
    W32Free(w);
    return r;
}

#define RRF_RT_REG_NONE 0x1
#define RRF_RT_REG_SZ 0x2
#define RRF_RT_REG_EXPAND_SZ 0x4
#define RRF_RT_REG_BINARY 0x8
#define RRF_RT_REG_DWORD 0x10
#define RRF_RT_REG_MULTI_SZ 0x20
#define RRF_RT_REG_QWORD 0x40
#define RRF_NOEXPAND 0x10000000
static LONG GetValue(HKEY h, LPCWSTR Sub, LPCWSTR Name, DWORD Flags, LPDWORD Type, PVOID Data, LPDWORD Size, BOOLEAN Ansi)
{
    HKEY k = h;
    LONG r;
    if (Sub && *Sub) { r = advapi32_RegOpenKeyExW(h, Sub, 0, 0, &k); if (r) return r; }
    DWORD t = 0;
    r = QueryValue(k, Name, Ansi, &t, Data, Size);
    if (k != h) advapi32_RegCloseKey(k);
    if (r && r != ERROR_MORE_DATA) return r;
    DWORD bit = t == REG_NONE ? RRF_RT_REG_NONE : t == REG_SZ ? RRF_RT_REG_SZ : t == REG_EXPAND_SZ ? RRF_RT_REG_EXPAND_SZ :
                t == REG_BINARY ? RRF_RT_REG_BINARY : t == REG_DWORD ? RRF_RT_REG_DWORD : t == REG_MULTI_SZ ? RRF_RT_REG_MULTI_SZ :
                t == REG_QWORD ? RRF_RT_REG_QWORD : 0;
    if ((Flags & 0xFFFF) && !(Flags & bit)) return ERROR_UNSUPPORTED_TYPE;
    if (Type) *Type = t;
    return r;
}
LONG WINAPI advapi32_RegGetValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name, DWORD Flags, LPDWORD Type, PVOID Data, LPDWORD Size)
{
    return GetValue(h, Sub, Name, Flags, Type, Data, Size, FALSE);
}
LONG WINAPI advapi32_RegGetValueA(HKEY h, LPCSTR Sub, LPCSTR Name, DWORD Flags, LPDWORD Type, PVOID Data, LPDWORD Size)
{
    PWCHAR s = WideOf(Sub), n = WideOf(Name);
    LONG r = GetValue(h, s, n, Flags, Type, Data, Size, TRUE);
    W32Free(s); W32Free(n);
    return r;
}
LONG WINAPI advapi32_RegSetKeyValueW(HKEY h, LPCWSTR Sub, LPCWSTR Name, DWORD Type, LPCVOID Data, DWORD Size)
{
    HKEY k = h;
    LONG r;
    if (Sub && *Sub) { r = advapi32_RegCreateKeyW(h, Sub, &k); if (r) return r; }
    r = advapi32_RegSetValueExW(k, Name, 0, Type, Data, Size);
    if (k != h) advapi32_RegCloseKey(k);
    return r;
}

/* ------------------------------------------------------------ enumeration */
static REGKEY *NthChild(REGKEY *k, DWORD i)
{
    for (REGKEY *c = k->Child; c; c = c->Next) if (!c->Deleted && !i--) return c;
    return NULL;
}
static REGVAL *NthValue(REGKEY *k, DWORD i)
{
    for (REGVAL *v = k->Values; v; v = v->Next) if (!i--) return v;
    return NULL;
}

static LONG GiveName(LPCWSTR Name, PVOID Out, LPDWORD Len, BOOLEAN Ansi)
{
    ULONG n = wcslen(Name);
    if (!Out || !Len) return ERROR_INVALID_PARAMETER;
    if (Ansi) {
        CHAR tmp[520];
        ULONG a = W32WtoA(tmp, sizeof(tmp), Name, -1) - 1;
        if (*Len <= a) { *Len = a + 1; return ERROR_MORE_DATA; }
        memcpy(Out, tmp, a + 1);
        *Len = a;
    } else {
        if (*Len <= n) { *Len = n + 1; return ERROR_MORE_DATA; }
        memcpy(Out, Name, (n + 1) * 2);
        *Len = n;
    }
    return ERROR_SUCCESS;
}

static LONG EnumKey(HKEY h, DWORD i, PVOID Name, LPDWORD Len, PVOID Class, LPDWORD ClassLen, LPFILETIME Time, BOOLEAN Ansi)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    REGKEY *c = NthChild(k, i);
    LONG r = ERROR_NO_MORE_ITEMS;
    if (c) {
        r = GiveName(c->Name, Name, Len, Ansi);
        if (Class && ClassLen && *ClassLen) { if (Ansi) *(PCHAR)Class = 0; else *(PWCHAR)Class = 0; }
        if (ClassLen) *ClassLen = 0;
        if (Time) *Time = c->Time;
    }
    ExReleaseFastMutex(&Lock);
    return r;
}
LONG WINAPI advapi32_RegEnumKeyExW(HKEY h, DWORD i, LPWSTR Name, LPDWORD Len, LPDWORD Res, LPWSTR Class, LPDWORD ClassLen, LPFILETIME T)
{
    UNREFERENCED_PARAMETER(Res);
    return EnumKey(h, i, Name, Len, Class, ClassLen, T, FALSE);
}
LONG WINAPI advapi32_RegEnumKeyExA(HKEY h, DWORD i, LPSTR Name, LPDWORD Len, LPDWORD Res, LPSTR Class, LPDWORD ClassLen, LPFILETIME T)
{
    UNREFERENCED_PARAMETER(Res);
    return EnumKey(h, i, Name, Len, Class, ClassLen, T, TRUE);
}
LONG WINAPI advapi32_RegEnumKeyW(HKEY h, DWORD i, LPWSTR Name, DWORD Len) { return EnumKey(h, i, Name, &Len, NULL, NULL, NULL, FALSE); }
LONG WINAPI advapi32_RegEnumKeyA(HKEY h, DWORD i, LPSTR Name, DWORD Len) { return EnumKey(h, i, Name, &Len, NULL, NULL, NULL, TRUE); }

static LONG EnumValue(HKEY h, DWORD i, PVOID Name, LPDWORD Len, LPDWORD Type, LPBYTE Data, LPDWORD Size, BOOLEAN Ansi)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    REGVAL *v = NthValue(k, i);
    LONG r = ERROR_NO_MORE_ITEMS;
    if (v) {
        r = GiveName(v->Name, Name, Len, Ansi);
        if (r == ERROR_SUCCESS) r = GiveData(v, Ansi, Type, Data, Size);
    }
    ExReleaseFastMutex(&Lock);
    return r;
}
LONG WINAPI advapi32_RegEnumValueW(HKEY h, DWORD i, LPWSTR Name, LPDWORD Len, LPDWORD Res, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    return EnumValue(h, i, Name, Len, Type, Data, Size, FALSE);
}
LONG WINAPI advapi32_RegEnumValueA(HKEY h, DWORD i, LPSTR Name, LPDWORD Len, LPDWORD Res, LPDWORD Type, LPBYTE Data, LPDWORD Size)
{
    UNREFERENCED_PARAMETER(Res);
    return EnumValue(h, i, Name, Len, Type, Data, Size, TRUE);
}

static LONG QueryInfo(HKEY h, PVOID Class, LPDWORD ClassLen, LPDWORD SubKeys, LPDWORD MaxSub, LPDWORD MaxClass, LPDWORD Values,
                      LPDWORD MaxName, LPDWORD MaxData, LPDWORD Sec, LPFILETIME Time, BOOLEAN Ansi)
{
    LONG e;
    REGKEY *k = KeyOf(h, &e);
    if (!k) return e;
    ExAcquireFastMutex(&Lock);
    DWORD ns = 0, ms = 0, nv = 0, mn = 0, md = 0;
    for (REGKEY *c = k->Child; c; c = c->Next) if (!c->Deleted) { ns++; ms = MAX(ms, (DWORD)wcslen(c->Name)); }
    for (REGVAL *v = k->Values; v; v = v->Next) {
        nv++;
        mn = MAX(mn, (DWORD)wcslen(v->Name));
        md = MAX(md, Ansi && IsText(v->Type) ? v->Size / 2 + 1 : v->Size);
    }
    if (Class && ClassLen && *ClassLen) { if (Ansi) *(PCHAR)Class = 0; else *(PWCHAR)Class = 0; }
    if (ClassLen) *ClassLen = 0;
    if (SubKeys) *SubKeys = ns;
    if (MaxSub) *MaxSub = ms;
    if (MaxClass) *MaxClass = 0;
    if (Values) *Values = nv;
    if (MaxName) *MaxName = mn;
    if (MaxData) *MaxData = md;
    if (Sec) *Sec = 0;
    if (Time) *Time = k->Time;
    ExReleaseFastMutex(&Lock);
    return ERROR_SUCCESS;
}
LONG WINAPI advapi32_RegQueryInfoKeyW(HKEY h, LPWSTR C, LPDWORD CL, LPDWORD R, LPDWORD SK, LPDWORD MS, LPDWORD MC, LPDWORD V, LPDWORD MN, LPDWORD MD, LPDWORD S, LPFILETIME T)
{
    UNREFERENCED_PARAMETER(R);
    return QueryInfo(h, C, CL, SK, MS, MC, V, MN, MD, S, T, FALSE);
}
LONG WINAPI advapi32_RegQueryInfoKeyA(HKEY h, LPSTR C, LPDWORD CL, LPDWORD R, LPDWORD SK, LPDWORD MS, LPDWORD MC, LPDWORD V, LPDWORD MN, LPDWORD MD, LPDWORD S, LPFILETIME T)
{
    UNREFERENCED_PARAMETER(R);
    return QueryInfo(h, C, CL, SK, MS, MC, V, MN, MD, S, T, TRUE);
}

LONG WINAPI advapi32_RegFlushKey(HKEY h) { UNREFERENCED_PARAMETER(h); W32RegistryFlush(); return ERROR_SUCCESS; }
LONG WINAPI advapi32_RegNotifyChangeKeyValue(HKEY h, BOOL Sub, DWORD Filter, HANDLE Ev, BOOL Async)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Sub); UNREFERENCED_PARAMETER(Filter); UNREFERENCED_PARAMETER(Ev);
    /* nothing ever signals; a synchronous wait would never end, so say it isn't there */
    return Async ? ERROR_SUCCESS : ERROR_CALL_NOT_IMPLEMENTED;
}
LONG WINAPI advapi32_RegSaveKeyW(HKEY h, LPCWSTR f, PVOID sa) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(sa); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegSaveKeyA(HKEY h, LPCSTR f, PVOID sa) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(sa); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegLoadKeyW(HKEY h, LPCWSTR s, LPCWSTR f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegLoadKeyA(HKEY h, LPCSTR s, LPCSTR f) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(f); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegUnLoadKeyW(HKEY h, LPCWSTR s) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(s); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegUnLoadKeyA(HKEY h, LPCSTR s) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(s); return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegGetKeySecurity(HKEY h, DWORD i, PVOID sd, LPDWORD n) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); if (n) *n = 0; return ERROR_CALL_NOT_IMPLEMENTED; }
LONG WINAPI advapi32_RegSetKeySecurity(HKEY h, DWORD i, PVOID sd) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); return ERROR_SUCCESS; }

/* for ApexOS's own code (shell32's App Paths, the uninstall list in Control Panel) */
BOOLEAN W32RegReadString(HKEY Root_, LPCWSTR Sub, LPCWSTR Name, PWCHAR Out, ULONG Chars)
{
    HKEY k;
    if (advapi32_RegOpenKeyExW(Root_, Sub, 0, 0, &k)) return FALSE;
    DWORD t, sz = Chars * 2;
    LONG r = advapi32_RegQueryValueExW(k, Name, NULL, &t, (LPBYTE)Out, &sz);
    advapi32_RegCloseKey(k);
    if (r || !IsText(t)) return FALSE;
    Out[MIN(sz / 2, Chars - 1)] = 0;
    return TRUE;
}

/* ------------------------------------------------------------ security, answered simply */
static UCHAR FakeToken;
BOOL WINAPI advapi32_OpenProcessToken(HANDLE p, DWORD a, PHANDLE t) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(a); if (t) *t = (HANDLE)&FakeToken; return TRUE; }
BOOL WINAPI advapi32_OpenThreadToken(HANDLE th, DWORD a, BOOL s, PHANDLE t) { UNREFERENCED_PARAMETER(th); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(s); if (t) *t = NULL; W32SetLastError(ERROR_NO_TOKEN); return FALSE; }
BOOL WINAPI advapi32_LookupPrivilegeValueW(LPCWSTR s, LPCWSTR n, PLARGE_INTEGER l) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); if (l) l->QuadPart = 20; return TRUE; }
BOOL WINAPI advapi32_LookupPrivilegeValueA(LPCSTR s, LPCSTR n, PLARGE_INTEGER l) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); if (l) l->QuadPart = 20; return TRUE; }
BOOL WINAPI advapi32_AdjustTokenPrivileges(HANDLE t, BOOL d, PVOID n, DWORD l, PVOID p, LPDWORD r)
{
    UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(l); UNREFERENCED_PARAMETER(p);
    if (r) *r = 0;
    W32SetLastError(ERROR_SUCCESS);
    return TRUE;
}
BOOL WINAPI advapi32_GetTokenInformation(HANDLE t, DWORD c, PVOID i, DWORD l, LPDWORD r)
{
    UNREFERENCED_PARAMETER(t);
    /* TokenElevation (20) / TokenElevationType (18): an administrator, already elevated */
    if ((c == 20 || c == 18) && i && l >= 4) { *(PDWORD)i = c == 20 ? 1 : 1; if (r) *r = 4; return TRUE; }
    if (r) *r = 0;
    W32SetLastError(ERROR_CALL_NOT_IMPLEMENTED);
    return FALSE;
}
BOOL WINAPI advapi32_DuplicateTokenEx(HANDLE t, DWORD a, PVOID s, DWORD i, DWORD ty, PHANDLE o) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(ty); if (o) *o = (HANDLE)&FakeToken; return TRUE; }
BOOL WINAPI advapi32_ImpersonateSelf(DWORD l) { UNREFERENCED_PARAMETER(l); return TRUE; }
BOOL WINAPI advapi32_RevertToSelf(VOID) { return TRUE; }

BOOL WINAPI advapi32_AllocateAndInitializeSid(PVOID auth, BYTE n, DWORD a0, DWORD a1, DWORD a2, DWORD a3, DWORD a4, DWORD a5, DWORD a6, DWORD a7, PVOID *sid)
{
    UNREFERENCED_PARAMETER(auth);
    PUCHAR s = W32Alloc(8 + 4 * 8);
    if (!s || !sid) return FALSE;
    s[0] = 1; s[1] = n;
    if (auth) memcpy(s + 2, auth, 6); else s[7] = 5;
    DWORD a[8] = { a0, a1, a2, a3, a4, a5, a6, a7 };
    memcpy(s + 8, a, 4 * MIN(n, 8));
    *sid = s;
    return TRUE;
}
PVOID WINAPI advapi32_FreeSid(PVOID s) { W32Free(s); return NULL; }
BOOL WINAPI advapi32_CheckTokenMembership(HANDLE t, PVOID sid, PBOOL m) { UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(sid); if (m) *m = TRUE; return TRUE; }
BOOL WINAPI advapi32_EqualSid(PVOID a, PVOID b) { PUCHAR x = a, y = b; return x && y && x[1] == y[1] && !memcmp(x, y, 8 + 4 * x[1]); }
DWORD WINAPI advapi32_GetLengthSid(PVOID s) { return s ? 8 + 4 * ((PUCHAR)s)[1] : 0; }
BOOL WINAPI advapi32_IsValidSid(PVOID s) { return s && ((PUCHAR)s)[0] == 1 && ((PUCHAR)s)[1] <= 15; }
BOOL WINAPI advapi32_CopySid(DWORD n, PVOID d, PVOID s) { DWORD l = advapi32_GetLengthSid(s); if (n < l) return FALSE; memcpy(d, s, l); return TRUE; }
BOOL WINAPI advapi32_IsUserAnAdmin(VOID) { return TRUE; }
BOOL WINAPI advapi32_InitializeSecurityDescriptor(PVOID sd, DWORD r) { UNREFERENCED_PARAMETER(r); if (sd) memset(sd, 0, 20), ((PUCHAR)sd)[0] = 1; return TRUE; }
BOOL WINAPI advapi32_SetSecurityDescriptorDacl(PVOID sd, BOOL p, PVOID d, BOOL def) { UNREFERENCED_PARAMETER(sd); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(def); return TRUE; }
BOOL WINAPI advapi32_SetSecurityDescriptorOwner(PVOID sd, PVOID o, BOOL def) { UNREFERENCED_PARAMETER(sd); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(def); return TRUE; }
BOOL WINAPI advapi32_SetSecurityDescriptorGroup(PVOID sd, PVOID o, BOOL def) { UNREFERENCED_PARAMETER(sd); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(def); return TRUE; }
BOOL WINAPI advapi32_InitializeAcl(PVOID a, DWORD l, DWORD r) { UNREFERENCED_PARAMETER(r); if (a && l >= 8) memset(a, 0, 8), ((PUCHAR)a)[0] = 2, *(PUSHORT)((PUCHAR)a + 2) = (USHORT)l; return TRUE; }
BOOL WINAPI advapi32_AddAccessAllowedAce(PVOID a, DWORD r, DWORD m, PVOID s) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(r); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(s); return TRUE; }
BOOL WINAPI advapi32_SetFileSecurityW(LPCWSTR f, DWORD i, PVOID sd) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); return TRUE; }
BOOL WINAPI advapi32_SetFileSecurityA(LPCSTR f, DWORD i, PVOID sd) { UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(sd); return TRUE; }
DWORD WINAPI advapi32_SetEntriesInAclW(ULONG n, PVOID e, PVOID o, PVOID *nw) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(o); if (nw) *nw = NULL; return ERROR_SUCCESS; }
DWORD WINAPI advapi32_SetEntriesInAclA(ULONG n, PVOID e, PVOID o, PVOID *nw) { return advapi32_SetEntriesInAclW(n, e, o, nw); }
DWORD WINAPI advapi32_SetNamedSecurityInfoW(LPWSTR n, DWORD t, DWORD i, PVOID o, PVOID g, PVOID d, PVOID s) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(s); return ERROR_SUCCESS; }
DWORD WINAPI advapi32_SetNamedSecurityInfoA(LPSTR n, DWORD t, DWORD i, PVOID o, PVOID g, PVOID d, PVOID s) { UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(i); UNREFERENCED_PARAMETER(o); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(s); return ERROR_SUCCESS; }

BOOL WINAPI advapi32_GetUserNameW(LPWSTR Buf, LPDWORD Size)
{
    WCHAR u[64];
    RtlAnsiToUnicode(u, ARRAYSIZE(u), ShUserName[0] ? ShUserName : "User");
    DWORD n = wcslen(u) + 1;
    if (!Size || !Buf || *Size < n) { if (Size) *Size = n; W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(Buf, u, n * 2);
    *Size = n;
    return TRUE;
}
BOOL WINAPI advapi32_GetUserNameA(LPSTR Buf, LPDWORD Size)
{
    PCSTR u = ShUserName[0] ? ShUserName : "User";
    DWORD n = strlen(u) + 1;
    if (!Size || !Buf || *Size < n) { if (Size) *Size = n; W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memcpy(Buf, u, n);
    *Size = n;
    return TRUE;
}
BOOL WINAPI advapi32_LookupAccountSidW(LPCWSTR sys, PVOID sid, LPWSTR Name, LPDWORD NameLen, LPWSTR Dom, LPDWORD DomLen, LPDWORD Use)
{
    UNREFERENCED_PARAMETER(sys); UNREFERENCED_PARAMETER(sid);
    if (Use) *Use = 1;
    if (Dom && DomLen && *DomLen > 6) { wcscpy(Dom, L"APEXOS"); *DomLen = 6; }
    return advapi32_GetUserNameW(Name, NameLen);
}
BOOL WINAPI advapi32_LookupAccountSidA(LPCSTR sys, PVOID sid, LPSTR Name, LPDWORD NameLen, LPSTR Dom, LPDWORD DomLen, LPDWORD Use)
{
    UNREFERENCED_PARAMETER(sys); UNREFERENCED_PARAMETER(sid);
    if (Use) *Use = 1;
    if (Dom && DomLen && *DomLen > 6) { strcpy(Dom, "APEXOS"); *DomLen = 6; }
    return advapi32_GetUserNameA(Name, NameLen);
}

/* event log: a program's reports go to the debug log, where the Event Viewer can read them */
HANDLE WINAPI advapi32_RegisterEventSourceW(LPCWSTR s, LPCWSTR n) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); return (HANDLE)&FakeToken; }
HANDLE WINAPI advapi32_RegisterEventSourceA(LPCSTR s, LPCSTR n) { UNREFERENCED_PARAMETER(s); UNREFERENCED_PARAMETER(n); return (HANDLE)&FakeToken; }
BOOL WINAPI advapi32_DeregisterEventSource(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
BOOL WINAPI advapi32_ReportEventW(HANDLE h, WORD Type, WORD Cat, DWORD Id, PVOID Sid, WORD N, DWORD DataSize, LPCWSTR *Str, PVOID Data)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Cat); UNREFERENCED_PARAMETER(Sid); UNREFERENCED_PARAMETER(DataSize); UNREFERENCED_PARAMETER(Data);
    PW32_PROCESS P = W32CurrentProcess();
    DbgPrint("Event: %s %s %u: %S\n", P ? P->Name : "?", Type == 1 ? "error" : Type == 2 ? "warning" : "info", Id, N && Str ? Str[0] : L"");
    return TRUE;
}
BOOL WINAPI advapi32_ReportEventA(HANDLE h, WORD Type, WORD Cat, DWORD Id, PVOID Sid, WORD N, DWORD DataSize, LPCSTR *Str, PVOID Data)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Cat); UNREFERENCED_PARAMETER(Sid); UNREFERENCED_PARAMETER(DataSize); UNREFERENCED_PARAMETER(Data);
    PW32_PROCESS P = W32CurrentProcess();
    DbgPrint("Event: %s %s %u: %s\n", P ? P->Name : "?", Type == 1 ? "error" : Type == 2 ? "warning" : "info", Id, N && Str ? Str[0] : "");
    return TRUE;
}

/* services: none that a program can control */
#define ERROR_SERVICE_DOES_NOT_EXIST 1060
HANDLE WINAPI advapi32_OpenSCManagerW(LPCWSTR m, LPCWSTR d, DWORD a) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); return (HANDLE)&FakeToken; }
HANDLE WINAPI advapi32_OpenSCManagerA(LPCSTR m, LPCSTR d, DWORD a) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); return (HANDLE)&FakeToken; }
HANDLE WINAPI advapi32_OpenServiceW(HANDLE m, LPCWSTR n, DWORD a) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(a); W32SetLastError(ERROR_SERVICE_DOES_NOT_EXIST); return NULL; }
HANDLE WINAPI advapi32_OpenServiceA(HANDLE m, LPCSTR n, DWORD a) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(a); W32SetLastError(ERROR_SERVICE_DOES_NOT_EXIST); return NULL; }
BOOL WINAPI advapi32_CloseServiceHandle(HANDLE h) { UNREFERENCED_PARAMETER(h); return TRUE; }
HANDLE WINAPI advapi32_CreateServiceA(HANDLE m, LPCSTR n, LPCSTR d, DWORD a, DWORD t, DWORD s, DWORD e, LPCSTR p, LPCSTR g, LPDWORD tg, LPCSTR dep, LPCSTR u, LPCSTR pw)
{
    UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(d); UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(s);
    UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(tg); UNREFERENCED_PARAMETER(dep); UNREFERENCED_PARAMETER(u); UNREFERENCED_PARAMETER(pw);
    W32SetLastError(ERROR_ACCESS_DENIED_);
    return NULL;
}

/* CryptoAPI: random numbers are all most programs want */
BOOL WINAPI advapi32_CryptAcquireContextW(PULONG_PTR p, LPCWSTR c, LPCWSTR pr, DWORD t, DWORD f) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(pr); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(f); if (p) *p = 1; return TRUE; }
BOOL WINAPI advapi32_CryptAcquireContextA(PULONG_PTR p, LPCSTR c, LPCSTR pr, DWORD t, DWORD f) { UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(pr); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(f); if (p) *p = 1; return TRUE; }
BOOL WINAPI advapi32_CryptReleaseContext(ULONG_PTR p, DWORD f) { UNREFERENCED_PARAMETER(p); UNREFERENCED_PARAMETER(f); return TRUE; }
BOOL WINAPI advapi32_CryptGenRandom(ULONG_PTR p, DWORD n, LPBYTE b)
{
    UNREFERENCED_PARAMETER(p);
    static ULONG s;
    if (!s) s = KeQueryTickCount() * 2654435761u + (ULONG)__builtin_ia32_rdtsc();
    for (DWORD i = 0; i < n; i++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        b[i] = (BYTE)(s ^ (ULONG)__builtin_ia32_rdtsc());
    }
    return TRUE;
}
BOOLEAN WINAPI advapi32_SystemFunction036(PVOID b, ULONG n) { return advapi32_CryptGenRandom(1, n, b); }   /* RtlGenRandom */

BOOL WINAPI advapi32_InitiateSystemShutdownW(LPWSTR m, LPWSTR t, DWORD to, BOOL f, BOOL r) { UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(t); UNREFERENCED_PARAMETER(to); UNREFERENCED_PARAMETER(f); UNREFERENCED_PARAMETER(r); W32SetLastError(ERROR_ACCESS_DENIED_); return FALSE; }
BOOL WINAPI advapi32_GetCurrentHwProfileA(PVOID p) { if (p) memset(p, 0, 4 + 39 + 80); return TRUE; }
