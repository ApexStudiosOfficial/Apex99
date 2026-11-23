/*
 * px64mem.c - a 64-bit Linux program's address space (Milestone 39)
 *
 * The program sees two stretches: 64 KB - 1.75 GB (the low part; the top of the low 2 GB is
 * shared by every space, for Windows programs' stacks) and 4 GB - 128 TB. Mappings are kept as
 * VMAs; pages are only allocated when first touched (P64PageFault), so a program can reserve
 * terabytes with PROT_NONE the way Wine does. A file mapping reads its page in when touched;
 * MAP_SHARED file pages aren't written back yet.
 */
#include "px64.h"
#ifdef __x86_64__

#define LOW_BASE        0x10000ull
#define LOW_END         ((ULONGLONG)MM_SHARED_BASE)
#define TOP_DOWN_START  0x7FFFF0000000ull
#define MAP_SHARED      0x01
#define MAP_PRIVATE     0x02
#define MAP_FIXED       0x10
#define MAP_ANONYMOUS   0x20
#define MAP_32BIT       0x40
#define MAP_NORESERVE   0x4000
#define MAP_FIXED_NOREPLACE 0x100000
#define PG              4096ull

static BOOLEAN Usable(ULONGLONG a, ULONGLONG e)
{
    return (a >= LOW_BASE && e <= LOW_END && a < e) || (a >= MM_HIGH_BASE && e <= MM_HIGH_LIMIT && a < e);
}

VOID P64MemInit(PP64_PROCESS P)
{
    ExInitializeFastMutex(&P->VmLock);
    P->MmapTop = TOP_DOWN_START;
}

/* ------------------------------------------------------------ the VMA list */
static LONG FindVma(PP64_PROCESS P, ULONGLONG A)
{
    ULONG lo = 0, hi = P->VmaCount;
    while (lo < hi) {
        ULONG mid = (lo + hi) / 2;
        if (A < P->Vma[mid].Start) hi = mid;
        else if (A >= P->Vma[mid].End) lo = mid + 1;
        else return (LONG)mid;
    }
    return -1;
}

static BOOLEAN Reserve(PP64_PROCESS P, ULONG Extra)
{
    if (P->VmaCount + Extra <= P->VmaCap) return TRUE;
    ULONG cap = MAX(P->VmaCap * 2, P->VmaCount + Extra + 32);
    P64_VMA *n = ExAllocatePoolWithTag(NonPagedPool, cap * sizeof(P64_VMA), 'mV46');
    if (!n) return FALSE;
    if (P->Vma) { memcpy(n, P->Vma, P->VmaCount * sizeof(P64_VMA)); ExFreePool(P->Vma); }
    P->Vma = n;
    P->VmaCap = cap;
    return TRUE;
}

static VOID FreePages(PP64_PROCESS P, ULONGLONG A, ULONGLONG E)
{
    P->Pages -= MmRangeOp64(A, E, MM_RANGE_FREE, 0);
}

/* takes [A, E) out of every VMA (splitting them), freeing its pages */
static BOOLEAN CutRange(PP64_PROCESS P, ULONGLONG A, ULONGLONG E)
{
    if (!Reserve(P, 2)) return FALSE;
    for (ULONG i = 0; i < P->VmaCount;) {
        P64_VMA *v = &P->Vma[i];
        if (v->End <= A || v->Start >= E) { i++; continue; }
        ULONGLONG s = MAX(v->Start, A), e = MIN(v->End, E);
        FreePages(P, s, e);
        if (v->Start < s && v->End > e) {                   /* the middle goes: split */
            memmove(&P->Vma[i + 2], &P->Vma[i + 1], (P->VmaCount - i - 1) * sizeof(P64_VMA));
            P->Vma[i + 1] = *v;
            P->Vma[i + 1].Start = e;
            if (v->File) { P->Vma[i + 1].Offset += e - v->Start; InterlockedIncrement(&v->File->Refs); }
            P->VmaCount++;
            v->End = s;
            return TRUE;
        }
        if (v->Start < s) { v->End = s; i++; continue; }
        if (v->End > e) {
            if (v->File) v->Offset += e - v->Start;
            v->Start = e;
            i++;
            continue;
        }
        if (v->File) P64FileRelease(v->File);
        memmove(v, v + 1, (P->VmaCount - i - 1) * sizeof(P64_VMA));
        P->VmaCount--;
    }
    return TRUE;
}

static BOOLEAN InsertVma(PP64_PROCESS P, P64_VMA *N)
{
    if (!Reserve(P, 1)) return FALSE;
    ULONG i = 0;
    while (i < P->VmaCount && P->Vma[i].Start < N->Start) i++;
    memmove(&P->Vma[i + 1], &P->Vma[i], (P->VmaCount - i) * sizeof(P64_VMA));
    P->Vma[i] = *N;
    P->VmaCount++;
    return TRUE;
}

static BOOLEAN RangeFree(PP64_PROCESS P, ULONGLONG A, ULONGLONG E)
{
    for (ULONG i = 0; i < P->VmaCount; i++)
        if (P->Vma[i].Start < E && P->Vma[i].End > A) return FALSE;
    return TRUE;
}

/* a free stretch of Len bytes: top-down in the high part, or in the low part for MAP_32BIT */
static ULONGLONG FindFree(PP64_PROCESS P, ULONGLONG Len, BOOLEAN Low)
{
    ULONGLONG lo = Low ? LOW_BASE : MM_HIGH_BASE, top = Low ? LOW_END : P->MmapTop;
    for (LONG i = (LONG)P->VmaCount - 1; i >= -1; i--) {
        ULONGLONG gapEnd = top, gapStart = i >= 0 ? P->Vma[i].End : lo;
        if (i >= 0 && P->Vma[i].Start >= top) continue;
        if (i >= 0 && P->Vma[i].End > top) { top = P->Vma[i].Start; continue; }
        if (gapStart < lo) gapStart = lo;
        if (gapEnd > gapStart && gapEnd - gapStart >= Len) return gapEnd - Len;
        if (i >= 0) top = P->Vma[i].Start;
        if (top <= lo) break;
    }
    return 0;
}

LONGLONG P64MapAt(PP64_PROCESS P, ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, PP64_FILE File, ULONGLONG Off)
{
    Len = ALIGN_UP(Len, PG);
    if (!Len) return -L_EINVAL;
    ExAcquireFastMutex(&P->VmLock);
    LONGLONG r;
    if (Flags & (MAP_FIXED | MAP_FIXED_NOREPLACE)) {
        if ((Addr & (PG - 1)) || !Usable(Addr, Addr + Len)) { r = (Flags & MAP_FIXED_NOREPLACE) ? -L_EEXIST : -L_ENOMEM; goto out; }
        if ((Flags & MAP_FIXED_NOREPLACE) && !RangeFree(P, Addr, Addr + Len)) { r = -L_EEXIST; goto out; }
        if (!CutRange(P, Addr, Addr + Len)) { r = -L_ENOMEM; goto out; }
    } else {
        Addr &= ~(PG - 1);
        if (!Addr || !Usable(Addr, Addr + Len) || !RangeFree(P, Addr, Addr + Len))
            Addr = FindFree(P, Len, (Flags & MAP_32BIT) != 0);
        if (!Addr && !(Flags & MAP_32BIT)) Addr = FindFree(P, Len, TRUE);
        if (!Addr) { r = -L_ENOMEM; goto out; }
    }
    P64_VMA v = { Addr, Addr + Len, Prot, Flags, File, Off };
    if (File) InterlockedIncrement(&File->Refs);
    if (!InsertVma(P, &v)) { if (File) P64FileRelease(File); r = -L_ENOMEM; goto out; }
    r = (LONGLONG)Addr;
out:
    ExReleaseFastMutex(&P->VmLock);
    return r;
}

LONGLONG P64Mmap(ULONGLONG Addr, ULONGLONG Len, ULONG Prot, ULONG Flags, LONG Fd, ULONGLONG Off)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (!Len || (Off & (PG - 1))) return -L_EINVAL;
    if (Len > MM_HIGH_LIMIT) return -L_ENOMEM;
    PP64_FILE f = NULL;
    if (!(Flags & MAP_ANONYMOUS)) {
        f = P64FdGet(Fd);
        if (!f) return -L_EBADF;
        if (f->Type == P64F_ZERO || f->Type == P64F_NULL) { P64FileRelease(f); f = NULL; }
        else if (f->Type != P64F_FILE) { P64FileRelease(f); return -L_EACCES; }
    }
    LONGLONG r = P64MapAt(P, Addr, Len, Prot, Flags, f, Off);
    if (f) P64FileRelease(f);
    return r;
}

LONG P64Munmap(ULONGLONG Addr, ULONGLONG Len)
{
    PP64_PROCESS P = P64CurrentProcess();
    if ((Addr & (PG - 1)) || !Len) return -L_EINVAL;
    ExAcquireFastMutex(&P->VmLock);
    BOOLEAN ok = CutRange(P, Addr, Addr + ALIGN_UP(Len, PG));
    ExReleaseFastMutex(&P->VmLock);
    return ok ? 0 : -L_ENOMEM;
}

static ULONG PageFlags(ULONG Prot) { return MM_PAGE_USER | ((Prot & P64_PROT_WRITE) ? MM_PAGE_WRITE : 0); }

LONG P64Mprotect(ULONGLONG Addr, ULONGLONG Len, ULONG Prot)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (Addr & (PG - 1)) return -L_EINVAL;
    ULONGLONG E = Addr + ALIGN_UP(Len, PG);
    ExAcquireFastMutex(&P->VmLock);
    LONG r = 0;
    /* split the VMAs at the ends, then change the ones inside */
    for (int pass = 0; pass < 2; pass++) {
        ULONGLONG at = pass ? E : Addr;
        LONG i = FindVma(P, at);
        if (i < 0 || P->Vma[i].Start == at) continue;
        if (!Reserve(P, 1)) { r = -L_ENOMEM; goto out; }
        P64_VMA *v = &P->Vma[i];
        memmove(v + 2, v + 1, (P->VmaCount - i - 1) * sizeof(P64_VMA));
        v[1] = *v;
        v[1].Start = at;
        if (v->File) { v[1].Offset += at - v->Start; InterlockedIncrement(&v->File->Refs); }
        v->End = at;
        P->VmaCount++;
    }
    for (ULONGLONG a = Addr; a < E;) {
        LONG i = FindVma(P, a);
        if (i < 0) { r = -L_ENOMEM; a += PG; continue; }
        P64_VMA *v = &P->Vma[i];
        v->Prot = Prot;
        /* no access: the pages go (with their contents - which is wrong for a guard page over data;
           a kept-but-hidden page comes with signals) */
        if (Prot == 0) FreePages(P, v->Start, v->End);
        else MmRangeOp64(v->Start, v->End, MM_RANGE_PROTECT, PageFlags(Prot));
        a = v->End;
    }
out:
    ExReleaseFastMutex(&P->VmLock);
    return r;
}

LONGLONG P64Mremap(ULONGLONG Old, ULONGLONG OldLen, ULONGLONG NewLen, ULONG Flags, ULONGLONG NewAddr)
{
    PP64_PROCESS P = P64CurrentProcess();
    OldLen = ALIGN_UP(OldLen, PG);
    NewLen = ALIGN_UP(NewLen, PG);
    if ((Old & (PG - 1)) || !NewLen) return -L_EINVAL;
    ExAcquireFastMutex(&P->VmLock);
    LONG i = FindVma(P, Old);
    if (i < 0) { ExReleaseFastMutex(&P->VmLock); return -L_EFAULT; }
    P64_VMA v = P->Vma[i];
    if (NewLen <= OldLen) {
        CutRange(P, Old + NewLen, Old + OldLen);
        ExReleaseFastMutex(&P->VmLock);
        return (LONGLONG)Old;
    }
    /* grow in place when the next stretch is free */
    if (v.End == Old + OldLen && Usable(Old, Old + NewLen) && RangeFree(P, v.End, Old + NewLen)) {
        P->Vma[i].End = Old + NewLen;
        ExReleaseFastMutex(&P->VmLock);
        return (LONGLONG)Old;
    }
    ExReleaseFastMutex(&P->VmLock);
    if (!(Flags & 1)) return -L_ENOMEM;                     /* MREMAP_MAYMOVE */
    UNREFERENCED_PARAMETER(NewAddr);
    /* move: a new anonymous (or file) mapping, the pages moved across */
    LONGLONG n = P64MapAt(P, 0, NewLen, v.Prot, v.Flags & ~(MAP_FIXED | MAP_FIXED_NOREPLACE), v.File, v.File ? v.Offset + (Old - v.Start) : 0);
    if (n < 0) return n;
    ExAcquireFastMutex(&P->VmLock);
    for (ULONGLONG o = 0; o < OldLen; o += PG) {
        PVOID pg = MmUnmapPage64(Old + o);
        if (pg) MmMapPage64((ULONGLONG)n + o, pg, PageFlags(v.Prot));
    }
    ExReleaseFastMutex(&P->VmLock);
    P64Munmap(Old, OldLen);
    return n;
}

LONGLONG P64Brk(ULONGLONG Addr)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (!Addr || Addr < P->BrkStart) return (LONGLONG)P->Brk;
    ULONGLONG oldEnd = ALIGN_UP(P->Brk, PG), newEnd = ALIGN_UP(Addr, PG);
    if (newEnd > oldEnd) {
        ExAcquireFastMutex(&P->VmLock);
        BOOLEAN ok = Usable(oldEnd, newEnd) && RangeFree(P, oldEnd, newEnd);
        ExReleaseFastMutex(&P->VmLock);
        if (!ok || P64MapAt(P, oldEnd, newEnd - oldEnd, P64_PROT_READ | P64_PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, NULL, 0) < 0)
            return (LONGLONG)P->Brk;
    } else if (newEnd < oldEnd) {
        P64Munmap(newEnd, oldEnd - newEnd);
    }
    P->Brk = Addr;
    return (LONGLONG)Addr;
}

LONG P64Madvise(ULONGLONG Addr, ULONGLONG Len, LONG Advice)
{
    if (Advice != 4) return 0;                              /* MADV_DONTNEED: anonymous pages read as zero again */
    PP64_PROCESS P = P64CurrentProcess();
    ExAcquireFastMutex(&P->VmLock);
    ULONGLONG A = Addr & ~(PG - 1), E = ALIGN_UP(Addr + Len, PG);
    for (ULONG i = 0; i < P->VmaCount; i++) {
        P64_VMA *v = &P->Vma[i];
        if (v->End <= A || v->Start >= E || v->File || (v->Flags & MAP_SHARED)) continue;
        FreePages(P, MAX(v->Start, A), MIN(v->End, E));
    }
    ExReleaseFastMutex(&P->VmLock);
    return 0;
}

/* ------------------------------------------------------------ page faults */
static BOOLEAN FaultIn(PP64_PROCESS P, ULONGLONG Address, BOOLEAN Write)
{
    LONG i = FindVma(P, Address);
    if (i < 0) return FALSE;
    P64_VMA *v = &P->Vma[i];
    if (!v->Prot || (Write && !(v->Prot & P64_PROT_WRITE))) return FALSE;
    ULONGLONG page = Address & ~(PG - 1);
    BOOLEAN w;
    if (MmQueryPage64(page, &w)) return Write ? FALSE : TRUE;       /* already there (another thread) */
    PUCHAR pg = MiAllocatePages(1);
    if (!pg) return FALSE;
    memset(pg, 0, PG);
    if (v->File) {
        ULONGLONG off = v->Offset + (page - v->Start);
        P64ReadFile(v->File, pg, PG, (LONGLONG)off, FALSE);         /* past the end reads as zero */
    }
    if (!MmMapPage64(page, pg, PageFlags(v->Prot))) { MiFreePages(pg, 1); return FALSE; }
    P->Pages++;
    return TRUE;
}

BOOLEAN P64PageFault(ULONGLONG Address, BOOLEAN Write)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (!P) return FALSE;
    ExAcquireFastMutex(&P->VmLock);
    BOOLEAN ok = FaultIn(P, Address, Write);
    ExReleaseFastMutex(&P->VmLock);
    return ok;
}

/* before the kernel reads or writes a program's buffer: every page there, accessible */
BOOLEAN P64UserRange(ULONGLONG Addr, ULONGLONG Len, BOOLEAN Write)
{
    PP64_PROCESS P = P64CurrentProcess();
    if (!P) return FALSE;
    if (!Len) return TRUE;
    if (Addr + Len < Addr || !Usable(Addr & ~(PG - 1), ALIGN_UP(Addr + Len, PG))) return FALSE;
    ExAcquireFastMutex(&P->VmLock);
    BOOLEAN ok = TRUE;
    for (ULONGLONG a = Addr & ~(PG - 1); a < Addr + Len && ok; a += PG) {
        BOOLEAN w;
        if (MmQueryPage64(a, &w) && (w || !Write)) continue;
        LONG i = FindVma(P, a);
        ok = i >= 0 && P->Vma[i].Prot && (!Write || (P->Vma[i].Prot & P64_PROT_WRITE)) && FaultIn(P, a, FALSE);
    }
    ExReleaseFastMutex(&P->VmLock);
    return ok;
}

VOID P64MemFree(PP64_PROCESS P)
{
    MmAttachSpace(P->Space);
    for (ULONG i = 0; i < P->VmaCount; i++) {
        FreePages(P, P->Vma[i].Start, P->Vma[i].End);
        if (P->Vma[i].File) P64FileRelease(P->Vma[i].File);
    }
    if (P->Vma) ExFreePool(P->Vma);
    P->Vma = NULL;
    P->VmaCount = P->VmaCap = 0;
}
#endif
