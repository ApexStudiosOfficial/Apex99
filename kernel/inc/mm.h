/*
 * mm.h - Memory Manager
 *
 * Address space (like classic 32-bit NT, 2 GB / 2 GB split):
 *   0x00000000 - 0x7FFFFFFF   user space (Windows programs' spaces; NULL faults)
 *   0x80000000 - 0xDFFFFFFF   KSEG0: physical RAM (the first 1.5 GB), 4 MB pages (2 MB on x86-64)
 *   0xE0000000 - 0xFFBFFFFF   the I/O window: every device's memory (framebuffers, PCI BARs, the APIC)
 * Milestone 35: KSEG0 was 512 MB, with a window below 3 GB and devices above it mapped 1:1; now
 * three times the RAM is used, and all device memory goes through the one window.
 */
#ifndef _MM_H_
#define _MM_H_

#define PAGE_SIZE           4096
#define PAGE_SHIFT          12
#define LARGE_PAGE_SIZE     0x400000
#define MM_KSEG0_BASE       0x80000000u
#define MM_KSEG0_LIMIT      0x60000000u     /* 1.5 GB of RAM directly mapped (512 MB before Milestone 35) */
#define MM_IO_WINDOW_BASE   0xE0000000u
#define MM_IO_WINDOW_END    0xFFC00000u

#define BYTES_TO_PAGES(b)   (((b) + PAGE_SIZE - 1) >> PAGE_SHIFT)

typedef enum _MEMORY_CACHING_TYPE { MmNonCached = 0, MmCached = 1, MmWriteCombined = 2 } MEMORY_CACHING_TYPE;

VOID     MmInitSystem(PLOADER_PARAMETER_BLOCK LoaderBlock);
PVOID    MmMapIoSpace(PHYSICAL_ADDRESS PhysicalAddress, SIZE_T NumberOfBytes, MEMORY_CACHING_TYPE Cache);
VOID     MmUnmapIoSpace(PVOID BaseAddress, SIZE_T NumberOfBytes);
PHYSICAL_ADDRESS MmGetPhysicalAddress(PVOID BaseAddress);

/* physically contiguous allocations (DMA buffers) */
PVOID    MmAllocateContiguousMemorySpecifyCache(SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Lowest,
                                                PHYSICAL_ADDRESS Highest, PHYSICAL_ADDRESS Boundary,
                                                MEMORY_CACHING_TYPE Cache);
PVOID    MmAllocateContiguousMemory(SIZE_T NumberOfBytes, PHYSICAL_ADDRESS Highest);
VOID     MmFreeContiguousMemory(PVOID Base, SIZE_T NumberOfBytes);

/* the low 2 GB, in 4 KB pages, for Windows programs (apexwin/w32): Va is page aligned and
   below MM_USER_LIMIT; Page is a page from MiAllocatePages, which the mapping then uses */
#define MM_USER_LIMIT       0x80000000u
#define MM_SHARED_BASE      0x70000000u     /* from here up the low 2 GB is the same in every space... */
#ifdef __x86_64__
#define MM_SHARED_END       0x7FE00000u     /* ...except the last page table's worth, each space's own */
#else                                       /* (px64 has Wine's KUSER_SHARED_DATA at 0x7FFE0000 there) */
#define MM_SHARED_END       0x7FC00000u
#endif
BOOLEAN  MmMapUserPage(ULONG Va, PVOID Page);
PVOID    MmUnmapUserPage(ULONG Va);                 /* the page that was there (to free), or NULL */
PVOID    MmUserPageAddress(ULONG Va);               /* the kernel address of the page behind Va, or NULL */
/* each Windows program has its own low 2 GB; these all work on the loaded one */
typedef struct _MM_SPACE MM_SPACE, *PMM_SPACE;
PMM_SPACE MmCreateSpace(VOID);
VOID     MmDeleteSpace(PMM_SPACE Space);
PMM_SPACE MmAttachSpace(PMM_SPACE Space);           /* the current thread's space; returns the old one */
PMM_SPACE MmCurrentSpace(VOID);                     /* the one loaded now */
VOID     MiSwitchSpace(PVOID Space);

#ifdef __x86_64__
/* Milestone 39: 64-bit spaces also have 4 GB - 128 TB (kernel/nt's programs); these take any user
   address of the loaded space: the low 2 GB or that high part */
#define MM_HIGH_BASE        0x100000000ull
#define MM_HIGH_LIMIT       0x800000000000ull
#define MM_PAGE_WRITE       1
#define MM_PAGE_NOCACHE     2
#define MM_PAGE_USER        4           /* ring 3 may reach it (px64's programs) */
BOOLEAN  MmMapPage64(ULONGLONG Va, PVOID Page, ULONG Flags);
PVOID    MmUnmapPage64(ULONGLONG Va);
PVOID    MmQueryPage64(ULONGLONG Va, PBOOLEAN Writable);
BOOLEAN  MmProtectPage64(ULONGLONG Va, ULONG Flags);
VOID     MmEnableWriteProtect(VOID);
#define MM_RANGE_FREE       0
#define MM_RANGE_PROTECT    1
#define MM_RANGE_UNMAP      2           /* unmapped, but the pages aren't freed (shared memory objects') */
ULONG    MmRangeOp64(ULONGLONG Start, ULONGLONG End, ULONG Op, ULONG Flags);   /* skips missing tables */
#endif

/* raw page allocator used by the pool */
PVOID    MiAllocatePages(ULONG Count);
VOID     MiFreePages(PVOID Va, ULONG Count);

typedef struct _MM_STATISTICS {
    ULONG TotalPages;           /* usable RAM pages tracked */
    ULONG FreePages;
    ULONG InstalledMegabytes;   /* from the firmware memory map */
    ULONG KernelImagePages;
    ULONG BootModulePages;
} MM_STATISTICS;
extern MM_STATISTICS MmStatistics;

#endif
