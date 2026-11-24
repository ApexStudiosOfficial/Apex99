/*
 * mminit.c - Memory Manager: physical page database (bitmap), kernel page
 * directory, I/O space mapping and contiguous allocations.
 */
#include "../inc/apex.h"

#define MAX_PAGES       (MM_KSEG0_LIMIT >> PAGE_SHIFT)     /* 393216 pages = 1.5 GB */
#define PDE_PRESENT     0x001
#define PDE_WRITE       0x002
#define PDE_PWT         0x008
#define PDE_PCD         0x010
#define PDE_LARGE       0x080
#define PDE_GLOBAL      0x100
#define PDE_USER        0x004

/*
 * x86 uses one page directory of 4 MB pages for the whole 4 GB. x86-64 keeps the same picture
 * with 2 MB pages: four page directories side by side (2048 entries) map the low 4 GB through
 * the first PDPT, and the top 2 GB of the 64-bit space (0xFFFFFFFF80000000 up, where the kernel
 * is linked) mirrors 0x80000000-0xFFFFFFFF through the same two page directories. So kernel
 * addresses truncated to 32 bits still work, and pointers stay 32-bit values for 32-bit code.
 */
#ifdef __x86_64__
typedef ULONGLONG       PDE_T;
#define PDE_SHIFT       21
#define PT_ENTRIES      512
#define PDE_COUNT       2048
#define PD_PAGES        4
#else
typedef ULONG           PDE_T;
#define PDE_SHIFT       22
#define PT_ENTRIES      1024
#define PDE_COUNT       1024
#define PD_PAGES        1
#endif
#define MI_LARGE        (1u << PDE_SHIFT)
#define MI_PA(va)       ((ULONG)(ULONG_PTR)(va) - MM_KSEG0_BASE)        /* KSEG0 address -> physical */
#define MI_VA(pa)       ((PVOID)(ULONG_PTR)(MM_KSEG0_BASE + (ULONG)(pa)))

MM_STATISTICS MmStatistics;
ULONG MmKernelCr3;                              /* the kernel's own page tables (the other processors use them) */


/* the same write-combining setup on another processor */
VOID MiInitializePatOnThisProcessor(VOID);

static ULONG MiPageBitmap[MAX_PAGES / 32];      /* 1 = in use */
static ULONG MiHighestPage;                     /* exclusive */
static PDE_T *MiPageDirectory;                  /* kernel VA of the PD(s) */
#ifdef __x86_64__
static ULONGLONG *MiPml4, *MiPdptLow;           /* the live PML4 and the PDPT of its first 512 GB */
#endif
static ULONG MiIoWindowNext = MM_IO_WINDOW_BASE;
static ULONG MiIoWindowPhys[(MM_IO_WINDOW_END - MM_IO_WINDOW_BASE) >> PDE_SHIFT];

/* the first large page mapped one-to-one, while the other processors start (mp.c) */
VOID MmSetLowIdentity(BOOLEAN On)
{
    MiPageDirectory[0] = On ? (PDE_T)(PDE_PRESENT | PDE_WRITE | PDE_LARGE) : 0;
    __writecr3(__readcr3());
}

static inline BOOLEAN MiTest(ULONG p) { return (MiPageBitmap[p >> 5] >> (p & 31)) & 1; }
static inline VOID MiSet(ULONG p) { MiPageBitmap[p >> 5] |= 1u << (p & 31); }
static inline VOID MiClear(ULONG p) { MiPageBitmap[p >> 5] &= ~(1u << (p & 31)); }

static VOID MiMarkRange(ULONG Start, ULONG End, BOOLEAN Used)  /* physical byte range */
{
    ULONG first = Start >> PAGE_SHIFT;
    ULONG last = (End + PAGE_SIZE - 1) >> PAGE_SHIFT;
    if (last > MAX_PAGES) last = MAX_PAGES;
    for (ULONG p = first; p < last; p++) {
        if (Used && !MiTest(p)) { MiSet(p); MmStatistics.FreePages--; }
        else if (!Used && MiTest(p)) { MiClear(p); MmStatistics.FreePages++; }
    }
}

/* Write-combining for the frame buffer: PAT entry 1 (PWT alone) becomes WC. Without it the
   BIOS's MTRRs usually leave video memory uncached, and every pixel written to the screen
   is a separate slow bus write - the main cost of drawing games in a virtual machine. */
static BOOLEAN MiPatWc;
VOID MiInitializePatOnThisProcessor(VOID)
{
    if (!MiPatWc) return;
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" :: "c"(0x277), "a"(0x00070106), "d"(0x00070106));
    __asm__ volatile("wbinvd" ::: "memory");
    __writecr3(__readcr3());
}

static VOID MiInitializePat(VOID)
{
    if (!(KeProcessorInfo.FeatureEdx & (1 << 16)) || KeHasBootOption("/NOPAT")) return;
    /* PA0 WB, PA1 WC, PA2 UC-, PA3 UC, PA4 WB, PA5 WC, PA6 UC-, PA7 UC */
    ULONG lo = 0x00070106, hi = 0x00070106;
    __asm__ volatile("wbinvd" ::: "memory");
    __asm__ volatile("wrmsr" :: "c"(0x277), "a"(lo), "d"(hi));
    __asm__ volatile("wbinvd" ::: "memory");
    __writecr3(__readcr3());
    MiPatWc = TRUE;
}

VOID MmInitSystem(PLOADER_PARAMETER_BLOCK Lb)
{
    MiInitializePat();
    memset(MiPageBitmap, 0xFF, sizeof(MiPageBitmap));
    MmStatistics.FreePages = 0;
    ULONGLONG installed = 0;

    for (ULONG i = 0; i < Lb->MemoryDescriptorCount; i++) {
        BOOT_MEMORY_DESCRIPTOR *d = &Lb->MemoryDescriptors[i];
        if (d->Type != 1) continue;
        installed += d->Length;
        ULONGLONG base = ALIGN_UP(d->BaseAddress, (ULONGLONG)PAGE_SIZE);
        ULONGLONG end = ALIGN_DOWN(d->BaseAddress + d->Length, (ULONGLONG)PAGE_SIZE);
        if (end > MM_KSEG0_LIMIT) end = MM_KSEG0_LIMIT;
        if (base >= end) continue;
        MiMarkRange((ULONG)base, (ULONG)end, FALSE);
        if ((end >> PAGE_SHIFT) > MiHighestPage) MiHighestPage = (ULONG)(end >> PAGE_SHIFT);
    }
    MmStatistics.InstalledMegabytes = (ULONG)((installed + 0x80000) >> 20);

    /* things that must never be handed out */
    MiMarkRange(0, 0x100000, TRUE);                                   /* real-mode area, loader data */
    MiMarkRange(Lb->KernelPhysicalBase, Lb->KernelPhysicalBase + Lb->KernelImageSize, TRUE);
    MiMarkRange(LOADER_FILEBUF_PHYS, Lb->HighestPhysicalUsed, TRUE);  /* boot modules */
    MmStatistics.KernelImagePages = BYTES_TO_PAGES(Lb->KernelImageSize);
    MmStatistics.BootModulePages = BYTES_TO_PAGES(Lb->HighestPhysicalUsed - LOADER_FILEBUF_PHYS);

    /* kernel page directory: KSEG0 maps the first 1.5 GB with large pages */
    MiPageDirectory = MiAllocatePages(PD_PAGES);
    if (!MiPageDirectory)
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 1, MmStatistics.FreePages, 0, 0);
    memset(MiPageDirectory, 0, PD_PAGES * PAGE_SIZE);
    for (ULONG i = 0; i < MM_KSEG0_LIMIT / MI_LARGE; i++)
        MiPageDirectory[(MM_KSEG0_BASE >> PDE_SHIFT) + i] = ((PDE_T)i << PDE_SHIFT) | PDE_PRESENT | PDE_WRITE | PDE_LARGE;
#ifdef __x86_64__
    ULONGLONG *pml4 = MiAllocatePages(3), *pdptLow = pml4 + 512, *pdptHigh = pml4 + 1024;
    MiPml4 = pml4;
    MiPdptLow = pdptLow;
    if (!pml4)
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 1, MmStatistics.FreePages, 1, 0);
    memset(pml4, 0, 3 * PAGE_SIZE);
    for (ULONG i = 0; i < 4; i++)
        pdptLow[i] = (MI_PA(MiPageDirectory) + i * PAGE_SIZE) | PDE_PRESENT | PDE_WRITE;
    pdptHigh[510] = pdptLow[2];
    pdptHigh[511] = pdptLow[3];
    /* the user bit on the levels above the low 2 GB and 4 GB up: a page is reachable from ring 3 only
       when every level has it, so KSEG0 (whose PDPT entries don't) stays the kernel's (Milestone 39) */
    pdptLow[0] |= PDE_USER;
    pdptLow[1] |= PDE_USER;
    pml4[0] = MI_PA(pdptLow) | PDE_PRESENT | PDE_WRITE | PDE_USER;
    pml4[511] = MI_PA(pdptHigh) | PDE_PRESENT | PDE_WRITE;
    __writecr3(MI_PA(pml4));
#else
    __writecr3(MI_PA(MiPageDirectory));
#endif
    MmKernelCr3 = (ULONG)__readcr3();
    MmStatistics.TotalPages = MmStatistics.FreePages;

    DbgPrint("Mm: %u MB installed, %u MB usable, kernel %u KB, boot files %u KB\n",
             MmStatistics.InstalledMegabytes, MmStatistics.FreePages / 256,
             MmStatistics.KernelImagePages * 4, MmStatistics.BootModulePages * 4);
}

static PVOID MiAllocateRange(ULONG Count, ULONG LowPage, ULONG HighPage, ULONG BoundaryPages)
{
    ULONG f = KiDisableInterrupts();
    if (HighPage > MiHighestPage) HighPage = MiHighestPage;
    for (ULONG start = LowPage; start + Count <= HighPage; ) {
        if (BoundaryPages && (start / BoundaryPages) != ((start + Count - 1) / BoundaryPages)) {
            start = ALIGN_UP(start + 1, BoundaryPages);
            continue;
        }
        ULONG run = 0;
        while (run < Count && !MiTest(start + run)) run++;
        if (run == Count) {
            for (ULONG i = 0; i < Count; i++) MiSet(start + i);
            MmStatistics.FreePages -= Count;
            KiRestoreInterrupts(f);
            return MI_VA(start << PAGE_SHIFT);
        }
        start += run + 1;
    }
    KiRestoreInterrupts(f);
    return NULL;
}

PVOID MiAllocatePages(ULONG Count)
{
    return MiAllocateRange(Count, 0x100000 >> PAGE_SHIFT, MAX_PAGES, 0);
}

VOID MiFreePages(PVOID Va, ULONG Count)
{
    ULONG f = KiDisableInterrupts();
    ULONG p = MI_PA(Va) >> PAGE_SHIFT;
    for (ULONG i = 0; i < Count; i++)
        if (MiTest(p + i)) { MiClear(p + i); MmStatistics.FreePages++; }
    KiRestoreInterrupts(f);
}

PVOID MmAllocateContiguousMemorySpecifyCache(SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Lowest,
                                             PHYSICAL_ADDRESS Highest, PHYSICAL_ADDRESS Boundary,
                                             MEMORY_CACHING_TYPE Cache)
{
    UNREFERENCED_PARAMETER(Cache);
    ULONG count = BYTES_TO_PAGES(NumberOfBytes);
    ULONG low = (ULONG)(Lowest >> PAGE_SHIFT);
    if (low < (0x100000 >> PAGE_SHIFT)) low = 0x100000 >> PAGE_SHIFT;
    ULONGLONG hi = (Highest + 1) >> PAGE_SHIFT;
    if (hi > MAX_PAGES) hi = MAX_PAGES;
    PVOID va = MiAllocateRange(count, low, (ULONG)hi, (ULONG)(Boundary >> PAGE_SHIFT));
    if (va) memset(va, 0, count * PAGE_SIZE);
    return va;
}

PVOID MmAllocateContiguousMemory(SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Highest)
{
    return MmAllocateContiguousMemorySpecifyCache(NumberOfBytes, 0, Highest, 0, MmCached);
}

VOID MmFreeContiguousMemory(PVOID Base, SIZE_T NumberOfBytes)
{
    MiFreePages(Base, BYTES_TO_PAGES(NumberOfBytes));
}

/* ------------------------------------------------------------ the low 2 GB in 4 KB pages */
#define PTE_PRESENT     0x001
#define PTE_WRITE       0x002

/* Address spaces: each Windows program has its own low 2 GB. The kernel has one page
   directory; the low half of it holds the loaded space's 512 entries, swapped in when a
   thread of another space runs (threads without a space keep whatever is loaded). */
#define USER_PDES       (MM_USER_LIMIT >> PDE_SHIFT)
/* The top of it (MM_SHARED_BASE up) is the same in every space: Windows programs' thread
   stacks live there, so the kernel code they run (and the threads that wake them) can
   always reach what's on those stacks. */
#define SHARED_PDE      (MM_SHARED_BASE >> PDE_SHIFT)
#define TOP_PDE         (USER_PDES - 1)    /* MM_SHARED_END up: per space again */
#ifdef __x86_64__
/* Milestone 39: a 64-bit space also has the big part of the address space, 4 GB up to 128 TB
   (MM_HIGH_BASE - MM_HIGH_LIMIT), for the NT personality's programs (kernel/nt): the first PDPT's
   entries 4-511 and the PML4's entries 1-255, kept per space and copied in when it's loaded */
#define HIGH_PDPT_FIRST 4
#define HIGH_PML4_LAST  255
struct _MM_SPACE { PDE_T Pde[USER_PDES]; ULONG Users; BOOLEAN High; ULONGLONG Pdpt0[512]; ULONGLONG Pml4[256]; };
#else
struct _MM_SPACE { PDE_T Pde[USER_PDES]; ULONG Users; };
#endif
#ifdef __x86_64__
static VOID MiFreeHighTables(PMM_SPACE S);
#endif
static MM_SPACE MiDefaultSpace;
static PMM_SPACE MiLoadedSpace = &MiDefaultSpace;
static PDE_T MiSharedPde[USER_PDES - SHARED_PDE];

static VOID MiLoadSpace(PMM_SPACE S)
{
    if (!S || S == MiLoadedSpace) return;
    memcpy(MiPageDirectory, S->Pde, SHARED_PDE * sizeof(PDE_T));
    MiPageDirectory[TOP_PDE] = S->Pde[TOP_PDE];
#ifdef __x86_64__
    if (S->High || MiLoadedSpace->High) {
        memcpy(MiPdptLow + HIGH_PDPT_FIRST, S->Pdpt0 + HIGH_PDPT_FIRST, (512 - HIGH_PDPT_FIRST) * 8);
        memcpy(MiPml4 + 1, S->Pml4 + 1, HIGH_PML4_LAST * 8);
    }
#endif
    MiLoadedSpace = S;
    __writecr3(__readcr3());
}

PMM_SPACE MmCreateSpace(VOID)
{
    PMM_SPACE s = ExAllocatePoolZero(NonPagedPool, sizeof(MM_SPACE), 'cpSM');
    return s;
}

/* the page tables go; the caller has already unmapped (and freed) the pages */
VOID MmDeleteSpace(PMM_SPACE S)
{
    if (!S || S == &MiDefaultSpace) return;
    ULONG f = KiDisableInterrupts();
    if (MiLoadedSpace == S) MiLoadSpace(&MiDefaultSpace);
    KiRestoreInterrupts(f);
    for (ULONG i = 0; i < USER_PDES; i++)
        if ((i < SHARED_PDE || i == TOP_PDE) && (S->Pde[i] & PDE_PRESENT)) MiFreePages(MI_VA(S->Pde[i] & ~0xFFFu), 1);
#ifdef __x86_64__
    if (S->High) MiFreeHighTables(S);
#endif
    ExFreePool(S);
}

/* the current thread works in S (NULL: none of its own); returns what it had */
PMM_SPACE MmAttachSpace(PMM_SPACE S)
{
    PKTHREAD t = KeGetCurrentThread();
    ULONG f = KiDisableInterrupts();
    PMM_SPACE old = t->AddressSpace;
    t->AddressSpace = S;
    if (S) MiLoadSpace(S);
    KiRestoreInterrupts(f);
    return old;
}

PMM_SPACE MmCurrentSpace(VOID) { return MiLoadedSpace; }

/* the scheduler, switching to a thread (interrupts off) */
VOID MiSwitchSpace(PVOID Space) { if (Space) MiLoadSpace(Space); }

static PDE_T *MiUserPageTable(ULONG Va, BOOLEAN Create)
{
    ULONG i = Va >> PDE_SHIFT;
    PDE_T pde = MiPageDirectory[i];
    if (pde & PDE_PRESENT) return (pde & PDE_LARGE) ? NULL : (PDE_T *)MI_VA(pde & ~0xFFFu);
    if (!Create) return NULL;
    PDE_T *pt = MiAllocatePages(1);
    if (!pt) return NULL;
    memset(pt, 0, PAGE_SIZE);
    MiPageDirectory[i] = MI_PA(pt) | PDE_PRESENT | PDE_WRITE | PDE_USER;    /* ring 3 still needs it in the PTE too */
    if (i >= SHARED_PDE && i != TOP_PDE) MiSharedPde[i - SHARED_PDE] = MiPageDirectory[i];
    else MiLoadedSpace->Pde[i] = MiPageDirectory[i];
    return pt;
}

#define PTE_INDEX(va)   (((va) >> PAGE_SHIFT) & (PT_ENTRIES - 1))

BOOLEAN MmMapUserPage(ULONG Va, PVOID Page)
{
    if (Va >= MM_USER_LIMIT || (Va & (PAGE_SIZE - 1))) return FALSE;
    ULONG f = KiDisableInterrupts();
    PDE_T *pt = MiUserPageTable(Va, TRUE);
    if (!pt || (pt[PTE_INDEX(Va)] & PTE_PRESENT)) { KiRestoreInterrupts(f); return FALSE; }
    pt[PTE_INDEX(Va)] = MI_PA(Page) | PTE_PRESENT | PTE_WRITE;
    __invlpg((PVOID)(ULONG_PTR)Va);
    KiRestoreInterrupts(f);
    return TRUE;
}

PVOID MmUnmapUserPage(ULONG Va)
{
    if (Va >= MM_USER_LIMIT) return NULL;
    ULONG f = KiDisableInterrupts();
    PDE_T *pt = MiUserPageTable(Va, FALSE);
    PVOID page = NULL;
    if (pt && (pt[PTE_INDEX(Va)] & PTE_PRESENT)) {
        page = MI_VA(pt[PTE_INDEX(Va)] & ~0xFFFu);
        pt[PTE_INDEX(Va)] = 0;
        __invlpg((PVOID)(ULONG_PTR)(Va & ~0xFFFu));
    }
    KiRestoreInterrupts(f);
    return page;
}

PVOID MmUserPageAddress(ULONG Va)
{
    if (Va >= MM_USER_LIMIT) return NULL;
    PDE_T *pt = MiUserPageTable(Va, FALSE);
    if (!pt || !(pt[PTE_INDEX(Va)] & PTE_PRESENT)) return NULL;
    return (PUCHAR)MI_VA(pt[PTE_INDEX(Va)] & ~0xFFFu) + (Va & 0xFFF);
}

PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress)
{
    ULONG va = (ULONG)(ULONG_PTR)BaseAddress;       /* the high kernel mirror truncates to KSEG0 */
    if (va < MM_USER_LIMIT) {
        PVOID k = MmUserPageAddress(va);
        return k ? MI_PA(k) : 0;
    }
    if (va >= MM_KSEG0_BASE && va < MM_KSEG0_BASE + MM_KSEG0_LIMIT)
        return va - MM_KSEG0_BASE;
    if (va >= MM_IO_WINDOW_BASE && va < MM_IO_WINDOW_END)
        return MiIoWindowPhys[(va - MM_IO_WINDOW_BASE) >> PDE_SHIFT] + (va & (MI_LARGE - 1));
    return 0;
}

PVOID MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, MEMORY_CACHING_TYPE Cache)
{
    ULONG pa = (ULONG)PhysicalAddress;
    ULONGLONG end64 = (ULONGLONG)pa + (NumberOfBytes ? NumberOfBytes : 1);
    ULONG end = end64 > 0xFFFFFFFFull ? 0xFFFFFFFFu : (ULONG)end64;
    ULONG flags = PDE_PRESENT | PDE_WRITE | PDE_LARGE | (Cache == MmNonCached ? (PDE_PCD | PDE_PWT) :
                                                         Cache == MmWriteCombined && MiPatWc ? PDE_PWT : 0);

    if (end <= MM_KSEG0_LIMIT)
        return MI_VA(pa);

    ULONG f = KiDisableInterrupts();
    /* device memory: the I/O window, reusing frames already mapped */
    ULONG firstFrame = pa & ~(MI_LARGE - 1);
    ULONG frames = (ULONG)((((ULONGLONG)end + MI_LARGE - 1) & ~(ULONGLONG)(MI_LARGE - 1)) - firstFrame) / MI_LARGE;
    ULONG slots = (MM_IO_WINDOW_END - MM_IO_WINDOW_BASE) / MI_LARGE;
    for (ULONG s = 0; s + frames <= slots; s++) {
        ULONG va = MM_IO_WINDOW_BASE + s * MI_LARGE;
        if (va >= MiIoWindowNext) break;
        BOOLEAN match = TRUE;
        for (ULONG k = 0; k < frames && match; k++)
            match = MiIoWindowPhys[s + k] == firstFrame + k * MI_LARGE &&
                    (MiPageDirectory[(va >> PDE_SHIFT) + k] & PDE_PRESENT);
        if (match) {
            /* the framebuffer is mapped uncached first (the boot screen), write-combined later */
            if (Cache == MmWriteCombined)
                for (ULONG k = 0; k < frames; k++)
                    if ((MiPageDirectory[(va >> PDE_SHIFT) + k] & (PDE_PCD | PDE_PWT)) != (flags & (PDE_PCD | PDE_PWT))) {
                        MiPageDirectory[(va >> PDE_SHIFT) + k] = (firstFrame + k * MI_LARGE) | flags;
                        __invlpg((PVOID)(ULONG_PTR)(va + k * MI_LARGE));
                    }
            KiRestoreInterrupts(f);
            return (PVOID)(ULONG_PTR)(va + (pa - firstFrame));
        }
    }
    if (MiIoWindowNext + frames * MI_LARGE > MM_IO_WINDOW_END) {
        KiRestoreInterrupts(f);
        KeBugCheckEx(NO_MORE_SYSTEM_PTES, pa, NumberOfBytes, 0, 0);
    }
    ULONG va = MiIoWindowNext;
    for (ULONG k = 0; k < frames; k++) {
        ULONG slot = (va - MM_IO_WINDOW_BASE) / MI_LARGE + k;
        MiIoWindowPhys[slot] = firstFrame + k * MI_LARGE;
        MiPageDirectory[(va >> PDE_SHIFT) + k] = (firstFrame + k * MI_LARGE) | flags;
        __invlpg((PVOID)(ULONG_PTR)(va + k * MI_LARGE));
    }
    MiIoWindowNext += frames * MI_LARGE;
    KiRestoreInterrupts(f);
    return (PVOID)(ULONG_PTR)(va + (pa - firstFrame));
}

VOID MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes)
{
    /* I/O mappings are permanent in this version */
    UNREFERENCED_PARAMETER(BaseAddress);
    UNREFERENCED_PARAMETER(NumberOfBytes);
}

#ifdef __x86_64__
#define TBL_VA(e)       ((ULONGLONG *)MI_VA((ULONG)((e) & 0x7FFFF000ull)))
static VOID MiFreeTable(ULONGLONG *T, int Level)        /* Level 3 PDPT, 2 PD, 1 PT (the pages it maps are already gone) */
{
    if (Level > 1)
        for (ULONG i = 0; i < 512; i++) if (T[i] & PDE_PRESENT) MiFreeTable(TBL_VA(T[i]), Level - 1);
    MiFreePages(T, 1);
}

static VOID MiFreeHighTables(PMM_SPACE S)
{
    for (ULONG i = HIGH_PDPT_FIRST; i < 512; i++) if (S->Pdpt0[i] & PDE_PRESENT) MiFreeTable(TBL_VA(S->Pdpt0[i]), 2);
    for (ULONG i = 1; i <= HIGH_PML4_LAST; i++) if (S->Pml4[i] & PDE_PRESENT) MiFreeTable(TBL_VA(S->Pml4[i]), 3);
}

static ULONGLONG *MiNewTable(VOID)
{
    ULONGLONG *t = MiAllocatePages(1);
    if (t) memset(t, 0, PAGE_SIZE);
    return t;
}

/* the PTE for Va (in the high part of the loaded space), its tables made if Create */
static ULONGLONG *MiHighPte(ULONGLONG Va, BOOLEAN Create)
{
    PMM_SPACE s = MiLoadedSpace;
    if (s == &MiDefaultSpace) return NULL;
    ULONG i4 = (ULONG)(Va >> 39) & 511, i3 = (ULONG)(Va >> 30) & 511, i2 = (ULONG)(Va >> 21) & 511;
    ULONGLONG *pdpt;
    if (i4 == 0) pdpt = MiPdptLow;
    else {
        if (!(MiPml4[i4] & PDE_PRESENT)) {
            if (!Create) return NULL;
            ULONGLONG *t = MiNewTable();
            if (!t) return NULL;
            MiPml4[i4] = s->Pml4[i4] = MI_PA(t) | PDE_PRESENT | PDE_WRITE | PDE_USER;
            s->High = TRUE;
        }
        pdpt = TBL_VA(MiPml4[i4]);
    }
    if (!(pdpt[i3] & PDE_PRESENT)) {
        if (!Create) return NULL;
        ULONGLONG *t = MiNewTable();
        if (!t) return NULL;
        pdpt[i3] = MI_PA(t) | PDE_PRESENT | PDE_WRITE | PDE_USER;
        if (i4 == 0) { s->Pdpt0[i3] = pdpt[i3]; s->High = TRUE; }
    }
    ULONGLONG *pd = TBL_VA(pdpt[i3]);
    if (!(pd[i2] & PDE_PRESENT)) {
        if (!Create) return NULL;
        ULONGLONG *t = MiNewTable();
        if (!t) return NULL;
        pd[i2] = MI_PA(t) | PDE_PRESENT | PDE_WRITE | PDE_USER;
    }
    return TBL_VA(pd[i2]) + ((Va >> 12) & 511);
}

/* the PTE for any user address of the loaded space (the low 2 GB or the high part) */
static ULONGLONG *MiPte64(ULONGLONG Va, BOOLEAN Create)
{
    if (Va < MM_USER_LIMIT) {
        PDE_T *pt = MiUserPageTable((ULONG)Va, Create);
        return pt ? &pt[PTE_INDEX((ULONG)Va)] : NULL;
    }
    if (Va >= MM_HIGH_BASE && Va < MM_HIGH_LIMIT) return MiHighPte(Va, Create);
    return NULL;
}

BOOLEAN MmMapPage64(ULONGLONG Va, PVOID Page, ULONG Flags)
{
    if (Va & (PAGE_SIZE - 1)) return FALSE;
    ULONG f = KiDisableInterrupts();
    ULONGLONG *pte = MiPte64(Va, TRUE);
    if (!pte || (*pte & PTE_PRESENT)) { KiRestoreInterrupts(f); return FALSE; }
    *pte = MI_PA(Page) | PTE_PRESENT | ((Flags & MM_PAGE_WRITE) ? PTE_WRITE : 0) | ((Flags & MM_PAGE_NOCACHE) ? PDE_PCD : 0) |
           ((Flags & MM_PAGE_USER) ? PDE_USER : 0);
    __invlpg((PVOID)(ULONG_PTR)Va);
    KiRestoreInterrupts(f);
    return TRUE;
}

PVOID MmUnmapPage64(ULONGLONG Va)
{
    ULONG f = KiDisableInterrupts();
    ULONGLONG *pte = MiPte64(Va & ~0xFFFull, FALSE);
    PVOID page = NULL;
    if (pte && (*pte & PTE_PRESENT)) {
        page = MI_VA((ULONG)(*pte & 0x7FFFF000ull));
        *pte = 0;
        __invlpg((PVOID)(ULONG_PTR)(Va & ~0xFFFull));
    }
    KiRestoreInterrupts(f);
    return page;
}

/* the page behind Va (its kernel address), and whether it's writable; NULL if none */
PVOID MmQueryPage64(ULONGLONG Va, PBOOLEAN Writable)
{
    ULONG f = KiDisableInterrupts();
    ULONGLONG *pte = MiPte64(Va & ~0xFFFull, FALSE);
    PVOID r = NULL;
    if (pte && (*pte & PTE_PRESENT)) {
        r = (PUCHAR)MI_VA((ULONG)(*pte & 0x7FFFF000ull)) + (Va & 0xFFF);
        if (Writable) *Writable = (*pte & PTE_WRITE) != 0;
    }
    KiRestoreInterrupts(f);
    return r;
}

BOOLEAN MmProtectPage64(ULONGLONG Va, ULONG Flags)
{
    ULONG f = KiDisableInterrupts();
    ULONGLONG *pte = MiPte64(Va & ~0xFFFull, FALSE);
    BOOLEAN ok = pte && (*pte & PTE_PRESENT);
    if (ok) {
        *pte = (*pte & ~(ULONGLONG)(PTE_WRITE | PDE_PCD | PDE_USER)) | ((Flags & MM_PAGE_WRITE) ? PTE_WRITE : 0) |
               ((Flags & MM_PAGE_NOCACHE) ? PDE_PCD : 0) | ((Flags & MM_PAGE_USER) ? PDE_USER : 0);
        __invlpg((PVOID)(ULONG_PTR)(Va & ~0xFFFull));
    }
    KiRestoreInterrupts(f);
    return ok;
}

/* the page table covering Va (2 MB) in the loaded space, or NULL with *Skip = how far to go to
   the next place a table could be (the whole missing PML4/PDPT/PD entry) */
static ULONGLONG *MiTableFor(ULONGLONG Va, ULONGLONG *Skip)
{
    *Skip = (Va | 0x1FFFFFull) + 1 - Va;
    if (Va < MM_USER_LIMIT) {
        PDE_T *pt = MiUserPageTable((ULONG)Va, FALSE);
        return pt;
    }
    if (Va < MM_HIGH_BASE || Va >= MM_HIGH_LIMIT || MiLoadedSpace == &MiDefaultSpace) { *Skip = MM_HIGH_BASE > Va ? MM_HIGH_BASE - Va : ~0ull; return NULL; }
    ULONG i4 = (ULONG)(Va >> 39) & 511, i3 = (ULONG)(Va >> 30) & 511, i2 = (ULONG)(Va >> 21) & 511;
    ULONGLONG *pdpt = i4 ? (MiPml4[i4] & PDE_PRESENT ? TBL_VA(MiPml4[i4]) : NULL) : MiPdptLow;
    if (!pdpt) { *Skip = (Va | ((1ull << 39) - 1)) + 1 - Va; return NULL; }
    if (!(pdpt[i3] & PDE_PRESENT)) { *Skip = (Va | ((1ull << 30) - 1)) + 1 - Va; return NULL; }
    ULONGLONG *pd = TBL_VA(pdpt[i3]);
    if (!(pd[i2] & PDE_PRESENT)) return NULL;
    return TBL_VA(pd[i2]);
}

/* every page in [A, E) of the loaded space: MM_RANGE_FREE unmaps and frees them, MM_RANGE_PROTECT
   sets Flags on them; tables that aren't there are skipped whole. Returns the pages touched. */
ULONG MmRangeOp64(ULONGLONG A, ULONGLONG E, ULONG Op, ULONG Flags)
{
    ULONG n = 0;
    for (ULONGLONG va = A & ~0xFFFull; va < E;) {
        ULONG f = KiDisableInterrupts();
        ULONGLONG skip;
        ULONGLONG *pt = MiTableFor(va, &skip);
        if (pt) {
            ULONGLONG end = MIN(E, va + skip);
            for (; va < end; va += PAGE_SIZE) {
                ULONGLONG *pte = &pt[(va >> 12) & 511];
                if (!(*pte & PTE_PRESENT)) continue;
                if (Op == MM_RANGE_FREE || Op == MM_RANGE_UNMAP) {
                    if (Op == MM_RANGE_FREE) MiFreePages(MI_VA((ULONG)(*pte & 0x7FFFF000ull)), 1);
                    *pte = 0;
                } else {
                    *pte = (*pte & ~(ULONGLONG)(PTE_WRITE | PDE_PCD | PDE_USER)) | ((Flags & MM_PAGE_WRITE) ? PTE_WRITE : 0) |
                           ((Flags & MM_PAGE_NOCACHE) ? PDE_PCD : 0) | ((Flags & MM_PAGE_USER) ? PDE_USER : 0);
                }
                __invlpg((PVOID)(ULONG_PTR)va);
                n++;
            }
        } else {
            if (skip == ~0ull || va + skip < va) { KiRestoreInterrupts(f); break; }
            va += skip;
        }
        KiRestoreInterrupts(f);
    }
    return n;
}

/* ring-0 programs: read-only pages only stay read-only with CR0.WP */
VOID MmEnableWriteProtect(VOID) { __writecr0(__readcr0() | 0x10000); }
#endif

