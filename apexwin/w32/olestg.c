/*
 * olestg.c - OLE structured storage for Windows programs: compound files, read-only.
 *
 * StgOpenStorage opens a compound file ("docfile": the format of .doc, .xls, .msg and the
 * Microsoft text-to-speech voices' .vce files) and gives out IStorage objects for it and its
 * sub-storages, IStream objects for its streams (each read into memory when opened) and
 * IEnumSTATSTG for listing them. Writing (and StgCreateDocfile) isn't supported: opening for
 * writing fails with STG_E_ACCESSDENIED, which programs that only look in a file expect not
 * to see, and the others take as "read-only".
 *
 * The format: a 512-byte header; sectors of 512 (version 3) or 4096 bytes (version 4); the
 * FAT (sector chains), found through the DIFAT; the directory (128-byte entries in red-black
 * trees, one per storage); small streams (under 4096 bytes) in the mini stream, the root
 * entry's stream, in 64-byte mini sectors chained by the mini FAT.
 */
#include "w32.h"

typedef LONG HRESULT;
#define S_OK 0
#define S_FALSE 1
#define E_NOTIMPL ((HRESULT)0x80004001)
#define E_NOINTERFACE ((HRESULT)0x80004002)
#define E_POINTER ((HRESULT)0x80004003)
#define E_OUTOFMEMORY ((HRESULT)0x8007000E)
#define E_INVALIDARG ((HRESULT)0x80070057)
#define STG_E_FILENOTFOUND ((HRESULT)0x80030002)
#define STG_E_ACCESSDENIED ((HRESULT)0x80030005)
#define STG_E_INVALIDFUNCTION ((HRESULT)0x80030001)
#define STG_E_FILEALREADYEXISTS ((HRESULT)0x80030050)
#define STG_E_INVALIDHEADER ((HRESULT)0x800300FB)
#define STG_E_DOCFILECORRUPT ((HRESULT)0x80030109)
typedef struct { DWORD Data1; WORD Data2, Data3; BYTE Data4[8]; } GUID;
typedef const GUID *REFGUID;

HANDLE WINAPI kernel32_CreateFileW(LPCWSTR Name, DWORD Access, DWORD Share, LPSECURITY_ATTRIBUTES sa, DWORD Disp, DWORD Flags, HANDLE Template);
BOOL WINAPI kernel32_ReadFile(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Read, LPOVERLAPPED ov);
DWORD WINAPI kernel32_GetFileSize(HANDLE h, LPDWORD High);
BOOL WINAPI kernel32_CloseHandle(HANDLE h);
PVOID WINAPI ole32_CoTaskMemAlloc(SIZE_T n);

#define G(n, d1, d2, d3, a, b, c, d, e, f, g, h) static const GUID n = { d1, d2, d3, { a, b, c, d, e, f, g, h } }
G(IID_IUnknown,          0x00000000, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_IStorage,          0x0000000B, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_IStream,           0x0000000C, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_IEnumSTATSTG,      0x0000000D, 0x0000, 0x0000, 0xC0, 0, 0, 0, 0, 0, 0, 0x46);
G(IID_ISequentialStream, 0x0C733A30, 0x2A1C, 0x11CE, 0xAD, 0xE5, 0x00, 0xAA, 0x00, 0x44, 0x77, 0x3D);
static BOOLEAN Same(REFGUID a, const GUID *b) { return a && !memcmp(a, b, sizeof(GUID)); }
#define UNUSED(...) ((VOID)0)

typedef struct {
    LPWSTR pwcsName;
    DWORD type;
    ULONGLONG cbSize;
    FILETIME mtime, ctime, atime;
    DWORD grfMode, grfLocksSupported;
    GUID clsid;
    DWORD grfStateBits, reserved;
} STATSTG_;
enum { STGTY_STORAGE = 1, STGTY_STREAM = 2, STGTY_ROOT = 5 };
#define STATFLAG_NONAME 1

/* ------------------------------------------------------------ the file */
#define FREESECT 0xFFFFFFFF
#define ENDOFCHAIN 0xFFFFFFFE
#define NOSTREAM 0xFFFFFFFF

typedef struct {
    LONG Ref;
    PUCHAR Data;
    ULONG Size;
    ULONG SectorSize, MiniSize, Cutoff;
    PULONG Fat, MiniFat;
    ULONG FatCount, MiniFatCount;
    PUCHAR Dir;                     /* the directory, gathered */
    ULONG DirCount;
    PUCHAR Mini;                    /* the mini stream, gathered */
    ULONG MiniLen;
} CFILE;

static PUCHAR Sector(CFILE *f, ULONG Sid)
{
    ULONGLONG off = (ULONGLONG)(Sid + 1) * f->SectorSize;
    return off + f->SectorSize <= f->Size ? f->Data + off : NULL;
}

/* a chain of sectors into one buffer (W32Alloc'd); Len bytes of it are wanted, or all if ~0 */
static PUCHAR Gather(CFILE *f, ULONG Start, ULONG Len, PULONG Got)
{
    ULONG n = 0;
    for (ULONG s = Start; s < f->FatCount && n < 0x100000; s = f->Fat[s]) n++;
    ULONG total = n * f->SectorSize;
    if (Len != ~0u && Len < total) total = Len;
    PUCHAR b = W32Alloc(total ? total : 1);
    if (!b) return NULL;
    ULONG at = 0;
    for (ULONG s = Start; s < f->FatCount && at < total; s = f->Fat[s]) {
        PUCHAR p = Sector(f, s);
        if (!p) break;
        ULONG k = MIN(f->SectorSize, total - at);
        memcpy(b + at, p, k);
        at += k;
    }
    if (Got) *Got = at;
    return b;
}

static VOID FileRelease(CFILE *f)
{
    if (!f || --f->Ref) return;
    W32Free(f->Data);
    W32Free(f->Fat);
    W32Free(f->MiniFat);
    W32Free(f->Dir);
    W32Free(f->Mini);
    W32Free(f);
}

static HRESULT FileOpen(LPCWSTR Name, CFILE **Out)
{
    HANDLE h = kernel32_CreateFileW(Name, 0x80000000, 3, NULL, 3, 0x80, NULL);
    if (!h || h == (HANDLE)(LONG_PTR)-1) return STG_E_FILENOTFOUND;
    DWORD size = kernel32_GetFileSize(h, NULL), got = 0;
    PUCHAR d = size >= 512 && size < 0x10000000 ? W32Alloc(size) : NULL;
    BOOL ok = d && kernel32_ReadFile(h, d, size, &got, NULL) && got == size;
    kernel32_CloseHandle(h);
    if (!ok) { if (d) W32Free(d); return size < 512 ? STG_E_INVALIDHEADER : E_OUTOFMEMORY; }
    static const UCHAR sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    if (memcmp(d, sig, 8)) { W32Free(d); return STG_E_INVALIDHEADER; }
    CFILE *f = W32Alloc(sizeof(CFILE));
    if (!f) { W32Free(d); return E_OUTOFMEMORY; }
    f->Ref = 1;
    f->Data = d;
    f->Size = size;
    USHORT shift = *(PUSHORT)(d + 0x1E), mshift = *(PUSHORT)(d + 0x20);
    if (shift != 9 && shift != 12) { FileRelease(f); return STG_E_INVALIDHEADER; }
    f->SectorSize = 1u << shift;
    f->MiniSize = 1u << (mshift < 12 ? mshift : 6);
    f->Cutoff = *(PULONG)(d + 0x38);
    ULONG fatSectors = *(PULONG)(d + 0x2C), dirStart = *(PULONG)(d + 0x30);
    ULONG miniStart = *(PULONG)(d + 0x3C), miniSectors = *(PULONG)(d + 0x40);
    ULONG difat = *(PULONG)(d + 0x44), difatSectors = *(PULONG)(d + 0x48);
    ULONG per = f->SectorSize / 4;
    if (fatSectors > size / f->SectorSize + 1) { FileRelease(f); return STG_E_DOCFILECORRUPT; }

    /* the FAT, its sectors listed in the header's DIFAT and the DIFAT sectors after it */
    f->FatCount = fatSectors * per;
    f->Fat = W32Alloc(f->FatCount * 4 + 4);
    if (!f->Fat) { FileRelease(f); return E_OUTOFMEMORY; }
    ULONG k = 0;
    for (ULONG i = 0; i < 109 && k < fatSectors; i++, k++) {
        PUCHAR p = Sector(f, *(PULONG)(d + 0x4C + i * 4));
        if (!p) { FileRelease(f); return STG_E_DOCFILECORRUPT; }
        memcpy((PUCHAR)f->Fat + k * f->SectorSize, p, f->SectorSize);
    }
    for (ULONG s = difat, n = 0; k < fatSectors && n < difatSectors && s < ENDOFCHAIN - 1; n++) {
        PULONG ds = (PULONG)Sector(f, s);
        if (!ds) break;
        for (ULONG i = 0; i < per - 1 && k < fatSectors; i++, k++) {
            PUCHAR p = Sector(f, ds[i]);
            if (!p) { FileRelease(f); return STG_E_DOCFILECORRUPT; }
            memcpy((PUCHAR)f->Fat + k * f->SectorSize, p, f->SectorSize);
        }
        s = ds[per - 1];
    }

    /* the directory and the mini stream (the root entry's) and its FAT */
    ULONG dirBytes = 0;
    f->Dir = Gather(f, dirStart, ~0u, &dirBytes);
    f->DirCount = dirBytes / 128;
    if (!f->Dir || !f->DirCount || f->Dir[0x42] != STGTY_ROOT) { FileRelease(f); return STG_E_DOCFILECORRUPT; }
    ULONG got2 = 0;
    if (miniSectors && miniStart < ENDOFCHAIN - 1) {
        f->MiniFat = (PULONG)Gather(f, miniStart, miniSectors * f->SectorSize, &got2);
        f->MiniFatCount = got2 / 4;
    }
    ULONG rootStart = *(PULONG)(f->Dir + 0x74), rootSize = *(PULONG)(f->Dir + 0x78);
    if (rootSize && rootStart < ENDOFCHAIN - 1) f->Mini = Gather(f, rootStart, rootSize, &f->MiniLen);
    *Out = f;
    return S_OK;
}

static PUCHAR Entry(CFILE *f, ULONG i) { return i < f->DirCount ? f->Dir + i * 128 : NULL; }

/* a stream's bytes, W32Alloc'd */
static PUCHAR ReadStream(CFILE *f, ULONG Id, PULONG Len)
{
    PUCHAR e = Entry(f, Id);
    ULONG start = *(PULONG)(e + 0x74), size = *(PULONG)(e + 0x78);
    *Len = 0;
    if (size < f->Cutoff) {
        PUCHAR b = W32Alloc(size ? size : 1);
        if (!b) return NULL;
        ULONG at = 0, n = 0;
        for (ULONG s = start; s < f->MiniFatCount && at < size && n < 0x100000; s = f->MiniFat[s], n++) {
            ULONG off = s * f->MiniSize, k = MIN(f->MiniSize, size - at);
            if (!f->Mini || off + k > f->MiniLen) break;
            memcpy(b + at, f->Mini + off, k);
            at += k;
        }
        *Len = at;
        return b;
    }
    return Gather(f, start, size, Len);
}

/* the child of storage Parent named Name (compared without case), or NOSTREAM */
static ULONG FindIn(CFILE *f, ULONG Node, LPCWSTR Name, ULONG Depth)
{
    PUCHAR e = Entry(f, Node);
    if (!e || Depth > 64) return NOSTREAM;
    if (!_wcsicmp((LPCWSTR)e, Name)) return Node;
    ULONG r = FindIn(f, *(PULONG)(e + 0x44), Name, Depth + 1);
    return r != NOSTREAM ? r : FindIn(f, *(PULONG)(e + 0x48), Name, Depth + 1);
}
static ULONG FindChild(CFILE *f, ULONG Parent, LPCWSTR Name)
{
    PUCHAR e = Entry(f, Parent);
    return e && Name ? FindIn(f, *(PULONG)(e + 0x4C), Name, 0) : NOSTREAM;
}

static VOID StatOf(CFILE *f, ULONG Id, STATSTG_ *s, DWORD Flags, DWORD Mode)
{
    PUCHAR e = Entry(f, Id);
    memset(s, 0, sizeof(*s));
    if (!e) return;
    s->type = e[0x42] == STGTY_ROOT ? STGTY_STORAGE : e[0x42];
    s->cbSize = e[0x42] == STGTY_STREAM ? *(PULONG)(e + 0x78) : 0;
    memcpy(&s->ctime, e + 0x64, 8);
    memcpy(&s->mtime, e + 0x6C, 8);
    memcpy(&s->clsid, e + 0x50, 16);
    s->grfStateBits = *(PULONG)(e + 0x60);
    s->grfMode = Mode;
    if (!(Flags & STATFLAG_NONAME)) {
        ULONG n = MIN(*(PUSHORT)(e + 0x40), 64u);
        s->pwcsName = ole32_CoTaskMemAlloc(n + 2);
        if (s->pwcsName) { memcpy(s->pwcsName, e, n); s->pwcsName[n / 2] = 0; }
    }
}

/* ------------------------------------------------------------ IStream */
typedef struct { const PVOID *Vt; LONG Ref; CFILE *File; ULONG Id; PUCHAR Data; ULONG Len, Pos; } STREAM;
static const PVOID StreamVt[];
static HRESULT WINAPI SQi(STREAM *s, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_IStream) || Same(g, &IID_ISequentialStream)) { *o = s; s->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI SAddRef(STREAM *s) { return (ULONG)++s->Ref; }
static ULONG WINAPI SRelease(STREAM *s)
{
    LONG r = --s->Ref;
    if (!r) { W32Free(s->Data); FileRelease(s->File); W32Free(s); }
    return (ULONG)r;
}
static HRESULT WINAPI SRead(STREAM *s, PVOID b, ULONG n, ULONG *got)
{
    ULONG k = s->Pos < s->Len ? MIN(n, s->Len - s->Pos) : 0;
    if (k && b) memcpy(b, s->Data + s->Pos, k);
    s->Pos += k;
    if (got) *got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI SWrite(STREAM *s, const VOID *b, ULONG n, ULONG *done) { UNUSED(s, b); UNREFERENCED_PARAMETER(n); if (done) *done = 0; return STG_E_ACCESSDENIED; }
static HRESULT WINAPI SSeek(STREAM *s, LONGLONG d, DWORD o, ULONGLONG *now)
{
    LONGLONG base = o == 1 ? s->Pos : o == 2 ? s->Len : 0, p = base + d;
    if (o > 2) return STG_E_INVALIDFUNCTION;
    if (p < 0) return STG_E_INVALIDFUNCTION;
    s->Pos = (ULONG)MIN(p, (LONGLONG)0xFFFFFFFF);
    if (now) *now = s->Pos;
    return S_OK;
}
static HRESULT WINAPI SDenied(STREAM *s) { UNUSED(s); return STG_E_ACCESSDENIED; }
static HRESULT WINAPI SNotImpl(STREAM *s) { UNUSED(s); return E_NOTIMPL; }
static HRESULT WINAPI SOk(STREAM *s) { UNUSED(s); return S_OK; }
static HRESULT WINAPI SCopyTo(STREAM *s, PVOID To, ULONGLONG n, ULONGLONG *Read, ULONGLONG *Written)
{
    ULONG k = s->Pos < s->Len ? (ULONG)MIN(n, (ULONGLONG)(s->Len - s->Pos)) : 0, w = 0;
    HRESULT hr = S_OK;
    if (To && k) hr = ((HRESULT (WINAPI *)(PVOID, const VOID *, ULONG, ULONG *))(*(PVOID **)To)[4])(To, s->Data + s->Pos, k, &w);
    s->Pos += k;
    if (Read) *Read = k;
    if (Written) *Written = w;
    return hr;
}
static HRESULT WINAPI SStat(STREAM *s, STATSTG_ *st, DWORD Flags)
{
    if (!st) return E_POINTER;
    StatOf(s->File, s->Id, st, Flags, 0);
    st->cbSize = s->Len;
    return S_OK;
}
static HRESULT WINAPI SClone(STREAM *s, PVOID *o)
{
    if (!o) return E_POINTER;
    STREAM *c = W32Alloc(sizeof(STREAM));
    PUCHAR d = c ? W32Alloc(s->Len ? s->Len : 1) : NULL;
    if (!d) { if (c) W32Free(c); *o = NULL; return E_OUTOFMEMORY; }
    *c = *s;
    memcpy(d, s->Data, s->Len);
    c->Data = d;
    c->Ref = 1;
    c->File->Ref++;
    *o = c;
    return S_OK;
}
static const PVOID StreamVt[] = { SQi, SAddRef, SRelease, SRead, SWrite, SSeek, SDenied, SCopyTo, SOk, SOk, SNotImpl, SNotImpl, SStat, SClone };

/* ------------------------------------------------------------ IEnumSTATSTG */
typedef struct { const PVOID *Vt; LONG Ref; CFILE *File; PULONG Ids; ULONG Count, Pos; } ENUMSTG;
static const PVOID EnumVt[];
static HRESULT WINAPI EQi(ENUMSTG *e, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_IEnumSTATSTG)) { *o = e; e->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI EAddRef(ENUMSTG *e) { return (ULONG)++e->Ref; }
static ULONG WINAPI ERelease(ENUMSTG *e)
{
    LONG r = --e->Ref;
    if (!r) { W32Free(e->Ids); FileRelease(e->File); W32Free(e); }
    return (ULONG)r;
}
static HRESULT WINAPI ENext(ENUMSTG *e, ULONG n, STATSTG_ *Out, ULONG *Got)
{
    ULONG k = 0;
    while (k < n && e->Pos < e->Count) StatOf(e->File, e->Ids[e->Pos++], &Out[k++], 0, 0);
    if (Got) *Got = k;
    return k == n ? S_OK : S_FALSE;
}
static HRESULT WINAPI ESkip(ENUMSTG *e, ULONG n) { e->Pos = MIN(e->Pos + n, e->Count); return e->Pos < e->Count ? S_OK : S_FALSE; }
static HRESULT WINAPI EReset(ENUMSTG *e) { e->Pos = 0; return S_OK; }
static HRESULT WINAPI EClone(ENUMSTG *e, PVOID *o)
{
    if (!o) return E_POINTER;
    ENUMSTG *c = W32Alloc(sizeof(ENUMSTG));
    PULONG ids = c ? W32Alloc(e->Count * 4 + 4) : NULL;
    if (!ids) { if (c) W32Free(c); *o = NULL; return E_OUTOFMEMORY; }
    *c = *e;
    memcpy(ids, e->Ids, e->Count * 4);
    c->Ids = ids;
    c->Ref = 1;
    c->File->Ref++;
    *o = c;
    return S_OK;
}
static const PVOID EnumVt[] = { EQi, EAddRef, ERelease, ENext, ESkip, EReset, EClone };

static VOID Collect(CFILE *f, ULONG Node, PULONG Ids, PULONG Count, ULONG Max, ULONG Depth)
{
    PUCHAR e = Entry(f, Node);
    if (!e || Depth > 64 || *Count >= Max) return;
    Collect(f, *(PULONG)(e + 0x44), Ids, Count, Max, Depth + 1);
    if (*Count < Max) Ids[(*Count)++] = Node;
    Collect(f, *(PULONG)(e + 0x48), Ids, Count, Max, Depth + 1);
}

/* ------------------------------------------------------------ IStorage */
typedef struct { const PVOID *Vt; LONG Ref; CFILE *File; ULONG Id; } STORAGE;
static const PVOID StorageVt[];
static HRESULT NewStorage(CFILE *f, ULONG Id, PVOID *Out)
{
    STORAGE *s = W32Alloc(sizeof(STORAGE));
    if (!s) return E_OUTOFMEMORY;
    s->Vt = StorageVt;
    s->Ref = 1;
    s->File = f;
    f->Ref++;
    s->Id = Id;
    *Out = s;
    return S_OK;
}
static HRESULT WINAPI GQi(STORAGE *s, REFGUID g, PVOID *o)
{
    if (!o) return E_POINTER;
    if (Same(g, &IID_IUnknown) || Same(g, &IID_IStorage)) { *o = s; s->Ref++; return S_OK; }
    *o = NULL;
    return E_NOINTERFACE;
}
static ULONG WINAPI GAddRef(STORAGE *s) { return (ULONG)++s->Ref; }
static ULONG WINAPI GRelease(STORAGE *s)
{
    LONG r = --s->Ref;
    if (!r) { FileRelease(s->File); W32Free(s); }
    return (ULONG)r;
}
static HRESULT WINAPI GCreateStream(STORAGE *s, LPCWSTR n, DWORD m, DWORD r1, DWORD r2, PVOID *o) { UNUSED(s, n); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(r1); UNREFERENCED_PARAMETER(r2); if (o) *o = NULL; return STG_E_ACCESSDENIED; }
static HRESULT WINAPI GOpenStream(STORAGE *s, LPCWSTR Name, PVOID r1, DWORD Mode, DWORD r2, PVOID *o)
{
    UNUSED(r1); UNREFERENCED_PARAMETER(r2);
    if (!o) return E_POINTER;
    *o = NULL;
    if (Mode & 3) return STG_E_ACCESSDENIED;
    ULONG id = FindChild(s->File, s->Id, Name);
    PUCHAR e = Entry(s->File, id);
    if (!e || e[0x42] != STGTY_STREAM) return STG_E_FILENOTFOUND;
    STREAM *t = W32Alloc(sizeof(STREAM));
    if (!t) return E_OUTOFMEMORY;
    t->Data = ReadStream(s->File, id, &t->Len);
    if (!t->Data) { W32Free(t); return E_OUTOFMEMORY; }
    t->Vt = StreamVt;
    t->Ref = 1;
    t->File = s->File;
    s->File->Ref++;
    t->Id = id;
    *o = t;
    return S_OK;
}
static HRESULT WINAPI GCreateStorage(STORAGE *s, LPCWSTR n, DWORD m, DWORD r1, DWORD r2, PVOID *o) { UNUSED(s, n); UNREFERENCED_PARAMETER(m); UNREFERENCED_PARAMETER(r1); UNREFERENCED_PARAMETER(r2); if (o) *o = NULL; return STG_E_ACCESSDENIED; }
static HRESULT WINAPI GOpenStorage(STORAGE *s, LPCWSTR Name, PVOID Prio, DWORD Mode, PVOID Excl, DWORD r, PVOID *o)
{
    UNUSED(Prio, Excl); UNREFERENCED_PARAMETER(r);
    if (!o) return E_POINTER;
    *o = NULL;
    if (Mode & 3) return STG_E_ACCESSDENIED;
    ULONG id = FindChild(s->File, s->Id, Name);
    PUCHAR e = Entry(s->File, id);
    if (!e || e[0x42] != STGTY_STORAGE) return STG_E_FILENOTFOUND;
    return NewStorage(s->File, id, o);
}
static HRESULT WINAPI GDenied(STORAGE *s) { UNUSED(s); return STG_E_ACCESSDENIED; }
static HRESULT WINAPI GOk(STORAGE *s) { UNUSED(s); return S_OK; }
static HRESULT WINAPI GEnum(STORAGE *s, DWORD r1, PVOID r2, DWORD r3, PVOID *o)
{
    UNUSED(r2); UNREFERENCED_PARAMETER(r1); UNREFERENCED_PARAMETER(r3);
    if (!o) return E_POINTER;
    ENUMSTG *e = W32Alloc(sizeof(ENUMSTG));
    PULONG ids = e ? W32Alloc(s->File->DirCount * 4 + 4) : NULL;
    if (!ids) { if (e) W32Free(e); *o = NULL; return E_OUTOFMEMORY; }
    e->Vt = EnumVt;
    e->Ref = 1;
    e->File = s->File;
    s->File->Ref++;
    e->Ids = ids;
    PUCHAR me = Entry(s->File, s->Id);
    if (me) Collect(s->File, *(PULONG)(me + 0x4C), ids, &e->Count, s->File->DirCount, 0);
    *o = e;
    return S_OK;
}
static HRESULT WINAPI GStat(STORAGE *s, STATSTG_ *st, DWORD Flags)
{
    if (!st) return E_POINTER;
    StatOf(s->File, s->Id, st, Flags, 0x10);         /* STGM_SHARE_EXCLUSIVE | STGM_READ */
    return S_OK;
}
/* QueryInterface, AddRef, Release, CreateStream, OpenStream, CreateStorage, OpenStorage, CopyTo, MoveElementTo,
   Commit, Revert, EnumElements, DestroyElement, RenameElement, SetElementTimes, SetClass, SetStateBits, Stat */
static const PVOID StorageVt[] = { GQi, GAddRef, GRelease, GCreateStream, GOpenStream, GCreateStorage, GOpenStorage, GDenied, GDenied,
    GOk, GOk, GEnum, GDenied, GDenied, GDenied, GDenied, GDenied, GStat };

/* ------------------------------------------------------------ the API */
HRESULT WINAPI ole32_StgOpenStorage(LPCWSTR Name, PVOID Priority, DWORD Mode, PVOID Exclude, DWORD Reserved, PVOID *Out)
{
    UNUSED(Priority, Exclude); UNREFERENCED_PARAMETER(Reserved);
    if (!Out) return E_POINTER;
    *Out = NULL;
    if (!Name) return E_INVALIDARG;
    if (Mode & 3) { W32LOG("W32: StgOpenStorage: %ls for writing isn't supported\n", Name); return STG_E_ACCESSDENIED; }
    CFILE *f;
    HRESULT hr = FileOpen(Name, &f);
    if (hr) return hr;
    hr = NewStorage(f, 0, Out);
    FileRelease(f);
    return hr;
}

HRESULT WINAPI ole32_StgIsStorageFile(LPCWSTR Name)
{
    static const UCHAR sig[8] = { 0xD0, 0xCF, 0x11, 0xE0, 0xA1, 0xB1, 0x1A, 0xE1 };
    HANDLE h = kernel32_CreateFileW(Name, 0x80000000, 3, NULL, 3, 0x80, NULL);
    if (!h || h == (HANDLE)(LONG_PTR)-1) return STG_E_FILENOTFOUND;
    UCHAR b[8];
    DWORD got = 0;
    BOOL ok = kernel32_ReadFile(h, b, 8, &got, NULL) && got == 8 && !memcmp(b, sig, 8);
    kernel32_CloseHandle(h);
    return ok ? S_OK : S_FALSE;
}

HRESULT WINAPI ole32_StgCreateDocfile(LPCWSTR Name, DWORD Mode, DWORD Reserved, PVOID *Out)
{
    UNUSED(Name); UNREFERENCED_PARAMETER(Mode); UNREFERENCED_PARAMETER(Reserved);
    if (Out) *Out = NULL;
    return E_NOTIMPL;
}
