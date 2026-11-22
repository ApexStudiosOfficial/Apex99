/*
 * w32util.c - the Win32 subsystem's plumbing: ANSI and Unicode strings (code page
 * 1252), paths, file times, and running things on the desktop thread.
 */
#include "w32.h"

/* ------------------------------------------------------------ code page 1252 */
static const WCHAR Cp1252High[32] = {
    0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021, 0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
    0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014, 0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178,
};

static inline WCHAR CharAtoW(UCHAR c) { return c >= 0x80 && c < 0xA0 ? Cp1252High[c - 0x80] : c; }

static inline CHAR CharWtoA(WCHAR c)
{
    if (c < 0x80 || (c >= 0xA0 && c < 0x100)) return (CHAR)c;
    for (int i = 0; i < 32; i++) if (Cp1252High[i] == c) return (CHAR)(0x80 + i);
    return '?';
}

ULONG W32AtoW(PWCHAR Out, ULONG OutChars, LPCSTR In, LONG InLen)
{
    if (!In) { if (Out && OutChars) Out[0] = 0; return 0; }
    ULONG n = 0;
    BOOLEAN terminated = InLen < 0;
    if (InLen < 0) InLen = (LONG)strlen(In) + 1;
    for (LONG i = 0; i < InLen; i++) {
        if (Out) { if (n >= OutChars) break; Out[n] = CharAtoW((UCHAR)In[i]); }
        n++;
    }
    /* a string cut short still ends with its NUL; counted characters are just copied */
    if (terminated && Out && OutChars && n >= OutChars) Out[OutChars - 1] = 0;
    return n;
}

ULONG W32WtoA(PCHAR Out, ULONG OutSize, LPCWSTR In, LONG InLen)
{
    if (!In) { if (Out && OutSize) Out[0] = 0; return 0; }
    ULONG n = 0;
    BOOLEAN terminated = InLen < 0;
    if (InLen < 0) InLen = (LONG)wcslen(In) + 1;
    for (LONG i = 0; i < InLen; i++) {
        if (Out) { if (n >= OutSize) break; Out[n] = CharWtoA(In[i]); }
        n++;
    }
    if (terminated && Out && OutSize && n >= OutSize) Out[OutSize - 1] = 0;
    return n;
}

PWCHAR W32DupAtoW(LPCSTR In)
{
    if (!In || IS_INTRESOURCE(In)) return (PWCHAR)In;
    ULONG n = (ULONG)strlen(In) + 1;
    PWCHAR w = W32Alloc(n * 2);
    if (w) W32AtoW(w, n, In, -1);
    return w;
}

PCHAR W32DupWtoA(LPCWSTR In)
{
    if (!In || IS_INTRESOURCE(In)) return (PCHAR)In;
    ULONG n = (ULONG)wcslen(In) + 1;
    PCHAR a = W32Alloc(n);
    if (a) W32WtoA(a, n, In, -1);
    return a;
}

PWCHAR W32DupW(LPCWSTR In)
{
    if (!In || IS_INTRESOURCE(In)) return (PWCHAR)In;
    ULONG n = (ULONG)wcslen(In) + 1;
    PWCHAR w = W32Alloc(n * sizeof(WCHAR));
    if (w) memcpy(w, In, n * sizeof(WCHAR));
    return w;
}

VOID W32Utf8FromW(PCHAR Out, ULONG Size, LPCWSTR In)
{
    if (!In) { if (Size) Out[0] = 0; return; }
    ShUtf16ToUtf8(Out, Size, In, (ULONG)wcslen(In));
}

WCHAR W32Upper(WCHAR c)
{
    if (c >= 'a' && c <= 'z') return c - 32;
    if (c >= 0xE0 && c <= 0xFE && c != 0xF7) return c - 32;
    if (c == 0xFF) return 0x178;
    if (c >= 0x100 && c < 0x180 && (c & 1)) return c - 1;
    return c;
}

WCHAR W32Lower(WCHAR c)
{
    if (c >= 'A' && c <= 'Z') return c + 32;
    if (c >= 0xC0 && c <= 0xDE && c != 0xD7) return c + 32;
    if (c == 0x178) return 0xFF;
    if (c >= 0x100 && c < 0x180 && !(c & 1)) return c + 1;
    return c;
}

/* ------------------------------------------------------------ paths */
BOOLEAN W32FullPath(PW32_PROCESS P, LPCWSTR In, PWCHAR Out, ULONG Chars)
{
    WCHAR buf[MAX_PATH * 2];
    if (!In || !*In) { W32SetLastError(ERROR_PATH_NOT_FOUND); return FALSE; }
    if (!wcsncmp(In, L"\\\\?\\", 4) || !wcsncmp(In, L"\\\\.\\", 4)) In += 4;
    PCWSTR cur = P ? P->CurDir : L"C:\\";
    ULONG n = 0;
    if (In[0] && In[1] == L':') {
        buf[n++] = W32Upper(In[0]);
        buf[n++] = L':';
        In += 2;
        if (*In != L'\\' && *In != L'/') {
            /* "C:name": relative to the current folder when it is on that drive */
            if (W32Upper(cur[0]) == buf[0] && cur[1] == L':') {
                for (PCWSTR c = cur + 2; *c && n < ARRAYSIZE(buf) - 2; c++) buf[n++] = *c;
            }
            buf[n++] = L'\\';
        }
    } else if (In[0] == L'\\' || In[0] == L'/') {
        if (In[1] == L'\\' || In[1] == L'/') { W32SetLastError(ERROR_PATH_NOT_FOUND); return FALSE; }
        if (!wcsncmp(In, L"\\SystemRoot", 11) || !wcsncmp(In, L"\\Device", 7)) {
            wcsncpy(Out, In, Chars - 1);
            Out[Chars - 1] = 0;
            return TRUE;
        }
        buf[n++] = cur[0];
        buf[n++] = L':';
    } else {
        for (PCWSTR c = cur; *c && n < ARRAYSIZE(buf) - 2; c++) buf[n++] = *c;
        if (n && buf[n - 1] != L'\\') buf[n++] = L'\\';
    }
    for (; *In && n < ARRAYSIZE(buf) - 1; In++) buf[n++] = *In == L'/' ? L'\\' : *In;
    buf[n] = 0;
    /* tidy: \.\ and \..\ and doubled separators */
    WCHAR out[MAX_PATH * 2];
    ULONG o = 0, i = 0;
    out[o++] = buf[0]; out[o++] = buf[1];       /* "C:" */
    i = 2;
    while (buf[i]) {
        while (buf[i] == L'\\') i++;
        if (!buf[i]) break;
        ULONG s = i;
        while (buf[i] && buf[i] != L'\\') i++;
        ULONG len = i - s;
        if (len == 1 && buf[s] == L'.') continue;
        if (len == 2 && buf[s] == L'.' && buf[s + 1] == L'.') {
            while (o > 2 && out[o - 1] != L'\\') o--;
            if (o > 2) o--;
            continue;
        }
        /* trailing dots and spaces don't count on Windows */
        while (len && (buf[s + len - 1] == L'.' || buf[s + len - 1] == L' ') && !(len <= 2 && buf[s] == L'.')) len--;
        if (o + len + 2 >= ARRAYSIZE(out)) break;
        out[o++] = L'\\';
        for (ULONG k = 0; k < len; k++) out[o++] = buf[s + k];
    }
    if (o == 2) out[o++] = L'\\';
    out[o] = 0;
    if (o >= Chars) { W32SetLastError(ERROR_FILENAME_EXCED_RANGE); return FALSE; }
    wcscpy(Out, out);
    return TRUE;
}

/* ------------------------------------------------------------ times (ApexOS keeps local time, so UTC = local) */
VOID W32FileTimeFromNt(LARGE_INTEGER t, LPFILETIME Out)
{
    Out->dwLowDateTime = t.LowPart;
    Out->dwHighDateTime = (DWORD)t.HighPart;
}

LONGLONG W32NtFromFileTime(const FILETIME *t)
{
    return ((LONGLONG)t->dwHighDateTime << 32) | t->dwLowDateTime;
}

/* ------------------------------------------------------------ the desktop thread */
typedef struct _W32_CALL {
    struct _W32_CALL *Next;
    W32_DESKTOP_FN Fn;
    PVOID Ctx;
    KEVENT Done;
    BOOLEAN Async;
    PMM_SPACE Space;            /* a waiting caller's address space: Ctx may point into it */
} W32_CALL;

static W32_CALL *CallHead, **CallTail = &CallHead;
static PKTHREAD DesktopThread;
VOID ShWakeDesktop(VOID);

BOOLEAN W32IsDesktopThread(VOID)
{
    return DesktopThread && KeGetCurrentThread() == DesktopThread;
}

static VOID Queue(W32_CALL *c)
{
    ULONG f = KiDisableInterrupts();
    c->Next = NULL;
    *CallTail = c;
    CallTail = &c->Next;
    KiRestoreInterrupts(f);
    ShWakeDesktop();
}

VOID W32OnDesktop(W32_DESKTOP_FN Fn, PVOID Ctx)
{
    if (W32IsDesktopThread() || !DesktopThread) { Fn(Ctx); return; }
    W32_CALL c;
    memset(&c, 0, sizeof(c));
    c.Fn = Fn;
    c.Ctx = Ctx;
    c.Space = KeGetCurrentThread()->AddressSpace;
    KeInitializeEvent(&c.Done, NotificationEvent, FALSE);
    Queue(&c);
    KeWaitForSingleObject(&c.Done, Executive, KernelMode, FALSE, NULL);
}

VOID W32OnDesktopAsync(W32_DESKTOP_FN Fn, PVOID Ctx)
{
    if (W32IsDesktopThread()) { Fn(Ctx); return; }
    W32_CALL *c = ExAllocatePoolZero(NonPagedPool, sizeof(W32_CALL), 'lC23');
    if (!c) return;
    c->Fn = Fn;
    c->Ctx = Ctx;
    c->Async = TRUE;
    Queue(c);
}

VOID W32TopTick(VOID);

/* every pass of the desktop's loop (from ShGameDesktopTick) */
VOID W32DesktopTick(VOID)
{
    if (!DesktopThread) DesktopThread = KeGetCurrentThread();
    for (int n = 0; n < 64; n++) {
        ULONG f = KiDisableInterrupts();
        W32_CALL *c = CallHead;
        if (c) { CallHead = c->Next; if (!CallHead) CallTail = &CallHead; }
        KiRestoreInterrupts(f);
        if (!c) break;
        if (c->Space) {
            PMM_SPACE old = MmAttachSpace(c->Space);
            c->Fn(c->Ctx);
            MmAttachSpace(old);
        } else c->Fn(c->Ctx);
        if (c->Async) ExFreePool(c);
        else KeSetEvent(&c->Done, 0, FALSE);
    }
    if (W32Ready) { W32TopTick(); W32RegistryTick(); }
}

/* a copy in the kernel pool (seen from every program's space); ExFreePool it */
PWCHAR W32DupPoolW(LPCWSTR In)
{
    if (!In) return NULL;
    ULONG n = (ULONG)wcslen(In) + 1;
    PWCHAR w = ExAllocatePoolWithTag(NonPagedPool, n * sizeof(WCHAR), 'pD23');
    if (w) memcpy(w, In, n * sizeof(WCHAR));
    return w;
}
