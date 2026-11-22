/*
 * pxwow.c (x86-64) - 32-bit POSIX programs on 64-bit ApexOS.
 *
 * The program runs in compatibility mode (code segment 18h) on its own stack, which, like all
 * of its memory, is in the low 4 GB. Three kinds of small 32-bit stubs, written here at start,
 * take it back to 64-bit code (pxentry.asm):
 *   - system calls: AT_SYSINFO points at "call far 08:PxWowSyscall64; ret";
 *   - imports from apexos.dll: "push n; jmp far 08:PxWowThunkEntry", and PxWowDispatch makes
 *     the 64-bit call, the arguments laid out as the generated table (tools/mkpxwow.py) says;
 *   - a thread's function returning: "jmp far 08:PxWowReturned64".
 * Kernel addresses truncated to 32 bits are the low mirror of the kernel, so they work too.
 */
#include "pxp.h"

#ifdef __x86_64__

typedef struct { PCSTR Name; PVOID Fn; PCSTR Sig; } PX_WOW_EXPORT;
extern const PX_WOW_EXPORT PxWowExports[];
extern const ULONG PxWowExportCount;
extern VOID PxWowThunkEntry(VOID);
extern VOID PxWowSyscall64(VOID);
extern VOID PxWowReturned64(VOID);
extern ULONGLONG PxCallSysV(PVOID Fn, const ULONGLONG *Ints, const ULONGLONG *Xmm, ULONG StackCount, const ULONGLONG *Stack);
extern BOOLEAN PxWow32Available;
void *ApexGlGetProcAddress(const char *Name);

#define STUB_SIZE 16
static PUCHAR PxWowStubs;               /* [syscall][return][one per export] */
ULONG PxWowSyscallStub, PxWowReturnStub;

static VOID FarJump(PUCHAR p, PVOID Target)
{
    p[0] = 0xEA;
    *(PULONG)(p + 1) = (ULONG)(ULONG_PTR)Target;
    *(PUSHORT)(p + 5) = 0x08;
}

BOOLEAN PxWowInitialize(VOID)
{
    if (PxWowStubs) return TRUE;
    PUCHAR s = ExAllocatePoolZero(NonPagedPool, (2 + PxWowExportCount) * STUB_SIZE, 'wwxP');
    if (!s) return FALSE;
    ASSERT((ULONG_PTR)s < 0x100000000ull);
    /* system calls: call far 08:PxWowSyscall64 / ret */
    s[0] = 0x9A;
    *(PULONG)(s + 1) = (ULONG)(ULONG_PTR)PxWowSyscall64;
    *(PUSHORT)(s + 5) = 0x08;
    s[7] = 0xC3;
    /* a thread's function returned */
    FarJump(s + STUB_SIZE, PxWowReturned64);
    for (ULONG i = 0; i < PxWowExportCount; i++) {
        PUCHAR p = s + (2 + i) * STUB_SIZE;
        p[0] = 0x68;                                /* push imm32 */
        *(PULONG)(p + 1) = i;
        FarJump(p + 5, PxWowThunkEntry);
    }
    PxWowSyscallStub = (ULONG)(ULONG_PTR)s;
    PxWowReturnStub = (ULONG)(ULONG_PTR)(s + STUB_SIZE);
    PxWowStubs = s;
    return TRUE;
}

/* the 32-bit address a program's import of Name binds to, or 0 */
ULONG PxWowImport(PCSTR Name)
{
    if (!PxWowInitialize()) return 0;
    for (ULONG i = 0; i < PxWowExportCount; i++)
        if (!strcmp(PxWowExports[i].Name, Name)) return (ULONG)(ULONG_PTR)(PxWowStubs + (2 + i) * STUB_SIZE);
    return 0;
}

static ULONG StubFor(PVOID Fn)
{
    for (ULONG i = 0; i < PxWowExportCount; i++)
        if (PxWowExports[i].Fn == Fn) return (ULONG)(ULONG_PTR)(PxWowStubs + (2 + i) * STUB_SIZE);
    return 0;
}

/* a 32-bit program called import Index; Args: its arguments on the 32-bit stack */
ULONGLONG PxWowDispatch(ULONG Index, const ULONG *Args)
{
    if (Index >= PxWowExportCount) return 0;
    const PX_WOW_EXPORT *e = &PxWowExports[Index];
    ULONGLONG ints[6] = { 0 }, xmm[8] = { 0 }, stack[16];
    ULONG ni = 0, nx = 0, ns = 0;
    for (PCSTR s = e->Sig; *s; s++) {
        ULONGLONG v;
        BOOLEAN fp = *s == 'f' || *s == 'd';
        if (*s == 'd' || *s == 'q') { v = (ULONGLONG)Args[0] | (ULONGLONG)Args[1] << 32; Args += 2; }
        else v = *Args++;
        if (fp && nx < 8) xmm[nx++] = v;
        else if (!fp && ni < 6) ints[ni++] = v;
        else if (ns < ARRAYSIZE(stack)) stack[ns++] = v;
    }
    ULONGLONG r = PxCallSysV(e->Fn, ints, xmm, ns, stack);
    if (e->Fn == (PVOID)ApexGlGetProcAddress) r = r ? StubFor((PVOID)(ULONG_PTR)r) : 0;
    return (ULONG)r;
}

#endif
