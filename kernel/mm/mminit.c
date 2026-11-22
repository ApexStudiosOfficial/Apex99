/*
 * mminit.c - Memory Manager: physical page database (bitmap), kernel page
 * directory, I/O space mapping and contiguous allocations.
 */
#include "../inc/apex.h"

#define MAX_PAGES       (MM_KSEG0_LIMIT >> PAGE_SHIFT)     /* 131072 pages = 512 MB */
#define PDE_PRESENT     0x001
#define PDE_WRITE       0x002
#define PDE_PWT         0x008
#define PDE_PCD         0x010
#define PDE_LARGE       0x080
#define PDE_GLOBAL      0x100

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

    /* kernel page directory: KSEG0 maps the first 512 MB with large pages */
    MiPageDirectory = MiAllocatePages(PD_PAGES);
    if (!MiPageDirectory)
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 1, MmStatistics.FreePages, 0, 0);
    memset(MiPageDirectory, 0, PD_PAGES * PAGE_SIZE);
    for (ULONG i = 0; i < MM_KSEG0_LIMIT / MI_LARGE; i++)
        MiPageDirectory[(MM_KSEG0_BASE >> PDE_SHIFT) + i] = ((PDE_T)i << PDE_SHIFT) | PDE_PRESENT | PDE_WRITE | PDE_LARGE;
#ifdef __x86_64__
    ULONGLONG *pml4 = MiAllocatePages(3), *pdptLow = pml4 + 512, *pdptHigh = pml4 + 1024;
    if (!pml4)
        KeBugCheckEx(PHASE0_INITIALIZATION_FAILED, 1, MmStatistics.FreePages, 1, 0);
    memset(pml4, 0, 3 * PAGE_SIZE);
    for (ULONG i = 0; i < 4; i++)
        pdptLow[i] = (MI_PA(MiPageDirectory) + i * PAGE_SIZE) | PDE_PRESENT | PDE_WRITE;
    pdptHigh[510] = pdptLow[2];
    pdptHigh[511] = pdptLow[3];
    pml4[0] = MI_PA(pdptLow) | PDE_PRESENT | PDE_WRITE;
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
struct _MM_SPACE { PDE_T Pde[USER_PDES]; ULONG Users; };
static MM_SPACE MiDefaultSpace;
static PMM_SPACE MiLoadedSpace = &MiDefaultSpace;
static PDE_T MiSharedPde[USER_PDES - SHARED_PDE];

static VOID MiLoadSpace(PMM_SPACE S)
{
    if (!S || S == MiLoadedSpace) return;
    memcpy(MiPageDirectory, S->Pde, SHARED_PDE * sizeof(PDE_T));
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
    for (ULONG i = 0; i < SHARED_PDE; i++)
        if (S->Pde[i] & PDE_PRESENT) MiFreePages(MI_VA(S->Pde[i] & ~0xFFFu), 1);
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
    MiPageDirectory[i] = MI_PA(pt) | PDE_PRESENT | PDE_WRITE;
    if (i >= SHARED_PDE) MiSharedPde[i - SHARED_PDE] = MiPageDirectory[i];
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
    if (va >= MM_HIGH_MMIO_BASE)
        return va;
    if (va >= MM_IO_WINDOW_BASE && va < MM_IO_WINDOW_END)
        return MiIoWindowPhys[(va - MM_IO_WINDOW_BASE) >> PDE_SHIFT] + (va & (MI_LARGE - 1));
    return 0;
}

PVOID MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, MEMORY_CACHING_TYPE Cache)
{
    ULONG pa = (ULONG)PhysicalAddress;
    ULONG end = pa + (NumberOfBytes ? NumberOfBytes : 1);
    ULONG flags = PDE_PRESENT | PDE_WRITE | PDE_LARGE | (Cache == MmNonCached ? (PDE_PCD | PDE_PWT) :
                                                         Cache == MmWriteCombined && MiPatWc ? PDE_PWT : 0);

    if (end <= MM_KSEG0_LIMIT)
        return MI_VA(pa);

    ULONG f = KiDisableInterrupts();
    if (pa >= MM_HIGH_MMIO_BASE) {
        /* identity map the 4 MB frames that cover the range */
        for (ULONG frame = pa & ~(MI_LARGE - 1); frame < end && frame >= MM_HIGH_MMIO_BASE;
             frame += MI_LARGE) {
            if (!(MiPageDirectory[frame >> PDE_SHIFT] & PDE_PRESENT) || Cache == MmWriteCombined) {
                MiPageDirectory[frame >> PDE_SHIFT] = frame | flags;
                __invlpg((PVOID)(ULONG_PTR)frame);
            }
            if (frame + MI_LARGE == 0) break;
        }
        KiRestoreInterrupts(f);
        return (PVOID)(ULONG_PTR)pa;
    }

    /* below 3 GB but above KSEG0: use the I/O window, reusing frames already mapped */
    ULONG firstFrame = pa & ~(MI_LARGE - 1);
    ULONG frames = (ALIGN_UP(end, MI_LARGE) - firstFrame) / MI_LARGE;
    ULONG slots = (MM_IO_WINDOW_END - MM_IO_WINDOW_BASE) / MI_LARGE;
    for (ULONG s = 0; s + frames <= slots; s++) {
        ULONG va = MM_IO_WINDOW_BASE + s * MI_LARGE;
        if (va >= MiIoWindowNext) break;
        BOOLEAN match = TRUE;
        for (ULONG k = 0; k < frames && match; k++)
            match = MiIoWindowPhys[s + k] == firstFrame + k * MI_LARGE &&
                    (MiPageDirectory[(va >> PDE_SHIFT) + k] & PDE_PRESENT);
        if (match) {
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
