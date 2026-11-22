/*
 * kesym.c - the kernel's function names, for the stop screen and crash reports (Milestone 35).
 *
 * The build writes APEXKRNL.SYM next to APEXKRNL.EXE (tools/mksym.py): offsets from the image base
 * and names, stamped with the kernel's own PE TimeDateStamp. It is read once the file systems are up,
 * and only used when the stamp matches this kernel, so a report never names the wrong function.
 */
#include "../inc/apex.h"

#ifdef __x86_64__
#define KI_IMAGE_BASE 0xFFFFFFFF80100000ull
#else
#define KI_IMAGE_BASE 0x80100000u
#endif
extern CHAR __data_start__[];

typedef struct { ULONG Offset, Name; } KSYM;
static const KSYM *Syms;
static const CHAR *Names;
static ULONG SymCount, NamesSize;

ULONG KeKernelStamp(VOID)
{
    PUCHAR b = (PUCHAR)(ULONG_PTR)KI_IMAGE_BASE;
    if (b[0] != 'M' || b[1] != 'Z') return 0;
    ULONG pe = *(PULONG)(b + 0x3C);
    if (pe > 0x400 || memcmp(b + pe, "PE\0\0", 4)) return 0;
    return *(PULONG)(b + pe + 8);
}

/* is this an address inside the kernel's code? */
BOOLEAN KeIsKernelCode(ULONG_PTR Address)
{
    return Address >= KI_IMAGE_BASE + 0x1000 && Address < (ULONG_PTR)__data_start__;
}

NTSTATUS KeLoadKernelSymbols(PCWSTR Path)
{
    PUCHAR buf;
    ULONG size;
    if (Syms) return STATUS_SUCCESS;
    NTSTATUS st = IoReadWholeFile(Path, (PVOID *)&buf, &size);
    if (!NT_SUCCESS(st)) { DbgPrint("Ke: no kernel symbols (%S: %08x)\n", Path, st); return st; }
    ULONG stamp = KeKernelStamp();
    if (size < 24 || memcmp(buf, "APXSYM1\0", 8)) { ExFreePool(buf); return STATUS_INVALID_IMAGE_FORMAT; }
    ULONG fstamp = *(PULONG)(buf + 8), count = *(PULONG)(buf + 12), nsize = *(PULONG)(buf + 16);
    if ((ULONGLONG)24 + (ULONGLONG)count * 8 + nsize > size || !nsize) { ExFreePool(buf); return STATUS_INVALID_IMAGE_FORMAT; }
    if (fstamp != stamp) {
        DbgPrint("Ke: %S belongs to another build (%08x, this kernel %08x); not used\n", Path, fstamp, stamp);
        ExFreePool(buf);
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    buf[24 + count * 8 + nsize - 1] = 0;
    Names = (const CHAR *)buf + 24 + count * 8;
    NamesSize = nsize;
    SymCount = count;
    Syms = (const KSYM *)(buf + 24);
    DbgPrint("Ke: %u kernel function names loaded\n", count);
    return STATUS_SUCCESS;
}

/* "Function+0x1A" for a kernel address; FALSE (and the bare address) when there's no name for it */
static BOOLEAN Lookup(ULONG_PTR Address, ULONG Bias, PCHAR Out, ULONG OutSize)
{
    if (Syms && KeIsKernelCode(Address - Bias)) {
        ULONG off = (ULONG)(Address - Bias - KI_IMAGE_BASE), lo = 0, hi = SymCount;
        while (hi - lo > 1) {                                   /* the last entry at or below off */
            ULONG mid = (lo + hi) / 2;
            if (Syms[mid].Offset <= off) lo = mid; else hi = mid;
        }
        if (SymCount && Syms[lo].Offset <= off && Syms[lo].Name < NamesSize) {
            _snprintf(Out, OutSize, "%s+0x%X", Names + Syms[lo].Name, off + Bias - Syms[lo].Offset);
            return TRUE;
        }
    }
    _snprintf(Out, OutSize, "%p", (PVOID)Address);
    return FALSE;
}

BOOLEAN KeLookupSymbol(ULONG_PTR Address, PCHAR Out, ULONG OutSize) { return Lookup(Address, 0, Out, OutSize); }

/* the start of the function a return address is in, or 0 */
ULONG_PTR KeFunctionStart(ULONG_PTR ReturnAddress)
{
    if (!Syms || !SymCount || !KeIsKernelCode(ReturnAddress - 1)) return 0;
    ULONG off = (ULONG)(ReturnAddress - 1 - KI_IMAGE_BASE), lo = 0, hi = SymCount;
    while (hi - lo > 1) {
        ULONG mid = (lo + hi) / 2;
        if (Syms[mid].Offset <= off) lo = mid; else hi = mid;
    }
    return Syms[lo].Offset <= off ? KI_IMAGE_BASE + Syms[lo].Offset : 0;
}

/* a return address: the call is the byte before it (after a call that never returns, that's another function) */
BOOLEAN KeLookupReturnAddress(ULONG_PTR Address, PCHAR Out, ULONG OutSize) { return Lookup(Address, 1, Out, OutSize); }

/*
 * What called what: kernel code addresses found on a stack, innermost first. Without frame
 * pointers this is a scan, so a stale value can turn up; the first few are the useful ones.
 */
ULONG KeCaptureStack(ULONG_PTR Sp, ULONG_PTR Pc, ULONGLONG *Frames, ULONG Max)
{
    ULONG n = 0;
    if (Pc && KeIsKernelCode(Pc) && n < Max) Frames[n++] = Pc;
    PULONG_PTR sp = (PULONG_PTR)(Sp & ~(ULONG_PTR)(sizeof(ULONG_PTR) - 1));
    if ((ULONG_PTR)sp < 0x80000000u) return n;                 /* not a kernel stack */
    for (ULONG k = 0; k < 2048 && n < Max; k++) {
        if (k > 64 && (((ULONG_PTR)(sp + k)) & 0xFFF) == 0) break;   /* don't walk into an unmapped page */
        ULONG_PTR v = sp[k];
        if (KeIsKernelCode(v) && (!n || Frames[n - 1] != v)) Frames[n++] = v;
    }
    return n;
}
