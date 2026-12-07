/*
 * osloader.c - ApexOS Boot Manager, stage 2 (32-bit protected mode)
 *
 * Equivalent of NTLDR's OsLoader: takes the raw APEXKRNL.EXE the stub read
 * off the CD, maps its PE sections at the kernel's image base, turns on
 * paging with the kernel mapped into the upper 2 GB (KSEG0, 0x80000000+),
 * and transfers control to KiSystemStartup(LoaderBlock).
 */
#include "../inc/arc.h"
#include "../inc/apxlz.h"

typedef LULONG  u32;
typedef LUSHORT u16;
typedef LUCHAR  u8;

/* ----------------------------------------------------------- tiny helpers */
static inline void outb(u16 port, u8 v) { __asm__ volatile("outb %0, %1" :: "a"(v), "Nd"(port)); }
static inline u8 inb(u16 port) { u8 v; __asm__ volatile("inb %1, %0" : "=a"(v) : "Nd"(port)); return v; }

static void *memset_(void *d, int c, u32 n) { u8 *p = d; while (n--) *p++ = (u8)c; return d; }
static void *memcpy_(void *d, const void *s, u32 n) { u8 *p = d; const u8 *q = s; while (n--) *p++ = *q++; return d; }

static void serial_init(void)
{
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x80);
    outb(0x3F8, 0x01);        /* 115200 baud */
    outb(0x3F9, 0x00);
    outb(0x3FB, 0x03);
    outb(0x3FA, 0xC7);
    outb(0x3FC, 0x0B);
}

static void serial_puts(const char *s)
{
    while (*s) {
        int spin = 100000;
        while (!(inb(0x3FD) & 0x20) && --spin) { }
        outb(0x3F8, (u8)*s++);
    }
}

static void serial_hex(u32 v)
{
    char b[11] = "0x00000000";
    for (int i = 0; i < 8; i++) {
        u32 n = (v >> (28 - 4 * i)) & 0xF;
        b[2 + i] = (char)(n < 10 ? '0' + n : 'A' + n - 10);
    }
    serial_puts(b);
}

/* Paint the screen dark red and halt: there is no text mode any more. */
static void __attribute__((noreturn)) OslFatal(PLOADER_PARAMETER_BLOCK lb, const char *why)
{
    serial_puts("APXLDR: fatal: ");
    serial_puts(why);
    serial_puts("\r\n");
    BOOT_FRAMEBUFFER *fb = &lb->Framebuffer;
    if (fb->PhysicalBase) {
        u32 bpp = fb->BitsPerPixel / 8;
        for (u32 y = 0; y < fb->Height; y++) {
            u8 *row = (u8 *)(fb->PhysicalBase + y * fb->Pitch);
            for (u32 x = 0; x < fb->Width; x++) {
                row[x * bpp + 0] = 0x10;
                row[x * bpp + 1] = 0x10;
                row[x * bpp + 2] = 0x80;
            }
        }
    }
    for (;;) __asm__ volatile("cli; hlt");
}

/* ----------------------------------------------------------- PE structures */
#pragma pack(push, 1)
typedef struct {
    u16 Machine, NumberOfSections;
    u32 TimeDateStamp, PointerToSymbolTable, NumberOfSymbols;
    u16 SizeOfOptionalHeader, Characteristics;
} PE_FILE_HEADER;

typedef struct {
    u16 Magic;
    u8  MajorLinker, MinorLinker;
    u32 SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData;
    u32 AddressOfEntryPoint, BaseOfCode, BaseOfData, ImageBase;
    u32 SectionAlignment, FileAlignment;
    u16 OsMajor, OsMinor, ImgMajor, ImgMinor, SubMajor, SubMinor;
    u32 Win32Version, SizeOfImage, SizeOfHeaders, CheckSum;
    u16 Subsystem, DllCharacteristics;
} PE_OPTIONAL_HEADER32;

typedef struct {
    char Name[8];
    u32 VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData;
    u32 PointerToRelocations, PointerToLinenumbers;
    u16 NumberOfRelocations, NumberOfLinenumbers;
    u32 Characteristics;
} PE_SECTION_HEADER;
#pragma pack(pop)

/* ----------------------------------------------------------- main */
void OslMain(PLOADER_PARAMETER_BLOCK lb)
{
    serial_init();
    serial_puts("\r\nAPXLDR: Apex99 Boot Manager stage 2\r\n");

    lb->Magic = LOADER_BLOCK_MAGIC;
    lb->Size = sizeof(LOADER_PARAMETER_BLOCK);
    static const char *const options[] = {
        "/DEBUGPORT=COM1",
        "/DEBUGPORT=COM1",
        "/DEBUGPORT=COM1 /SAFEMODE /NOSOUND /NODISK /NOUSB /NOMOUSEINTEGRATION",
        "/DEBUGPORT=COM1 /NOSOUND",
        "/DEBUGPORT=COM1 /NODISK /NOUSB",
        "/DEBUGPORT=COM1 /NOMOUSEINTEGRATION",
        "/DEBUGPORT=COM1 /FSTEST",
        "/DEBUGPORT=COM1 /WLANSIM",                 /* Milestone 25 */
        "/DEBUGPORT=COM1 /BOOTLOG",                 /* Milestone 32 */
    };
    const char *cmd = options[lb->BootOptions <= 8 ? lb->BootOptions : 0];
    u32 n = 0;
    while (cmd[n] && n < sizeof(lb->CommandLine) - 1) { lb->CommandLine[n] = cmd[n]; n++; }
    const char *media = lb->BootMedia == 2 ? " /BOOTMEDIA=HDD" : " /BOOTMEDIA=CD";
    while (*media && n < sizeof(lb->CommandLine) - 1) lb->CommandLine[n++] = *media++;
    lb->CommandLine[n] = 0;
    serial_puts("APXLDR: options: ");
    serial_puts(lb->CommandLine);
    serial_puts("\r\n");

    if (lb->ModuleCount == 0)
        OslFatal(lb, "no kernel module");

    /* Setup stores the boot modules on a hard disk compressed (to fit in front of
       drive C:): unpack them after everything that was loaded, below 64 MB */
    u32 top = 0;
    for (u32 i = 0; i < lb->ModuleCount; i++) {
        u32 end = lb->Modules[i].PhysicalBase + lb->Modules[i].Size;
        if (end > top) top = end;
    }
    top = (top + 0xFFF) & ~0xFFFu;
    for (u32 i = 0; i < lb->ModuleCount; i++) {
        const u8 *src = (const u8 *)lb->Modules[i].PhysicalBase;
        u32 raw = apxlz_size(src, lb->Modules[i].Size);
        if (!raw) continue;
        if (top + raw > 0x04000000u)
            OslFatal(lb, "the boot files don't fit in memory");
        if (apxlz_decompress(src, lb->Modules[i].Size, (u8 *)top, raw) != raw)
            OslFatal(lb, "a boot file on the hard disk is damaged");
        lb->Modules[i].PhysicalBase = top;
        lb->Modules[i].Size = raw;
        top = (top + raw + 0xFFF) & ~0xFFFu;
    }

    u8 *file = (u8 *)lb->Modules[0].PhysicalBase;
    if (file[0] != 'M' || file[1] != 'Z')
        OslFatal(lb, "APEXKRNL.EXE: bad MZ signature");
    u32 lfanew = *(u32 *)(file + 0x3C);
    if (*(u32 *)(file + lfanew) != 0x00004550)
        OslFatal(lb, "APEXKRNL.EXE: bad PE signature");
    PE_FILE_HEADER *fh = (PE_FILE_HEADER *)(file + lfanew + 4);
    PE_OPTIONAL_HEADER32 *oh = (PE_OPTIONAL_HEADER32 *)(fh + 1);
    /* a PE32 kernel (x86) or a PE32+ one (x86-64, linked at 0xFFFFFFFF80100000: the top
       2 GB, which mirrors KSEG0's 32-bit addresses) */
    int amd64 = fh->Machine == 0x8664 && oh->Magic == 0x020B;
    if (!amd64 && (fh->Machine != 0x014C || oh->Magic != 0x010B))
        OslFatal(lb, "APEXKRNL.EXE: not an i386 PE32 or x86-64 PE32+ image");
    u32 imageBase = amd64 ? *(u32 *)((u8 *)oh + 24) : oh->ImageBase;
    if (amd64 && *(u32 *)((u8 *)oh + 28) != 0xFFFFFFFFu)
        OslFatal(lb, "APEXKRNL.EXE: a 64-bit kernel must be linked in the top 2 GB");
    if (imageBase < KSEG0_BASE + 0x100000)
        OslFatal(lb, "APEXKRNL.EXE: image base below KSEG0");
    if (amd64) {
        u32 r[4];
        __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(0x80000000u), "c"(0));
        u32 maxExt = r[0];
        r[3] = 0;
        if (maxExt >= 0x80000001u)
            __asm__ volatile("cpuid" : "=a"(r[0]), "=b"(r[1]), "=c"(r[2]), "=d"(r[3]) : "a"(0x80000001u), "c"(0));
        if (!(r[3] & (1u << 29)))
            OslFatal(lb, "this is the 64-bit (x86-64) edition of Apex99, and this processor is 32-bit only");
    }

    u32 phys = imageBase - KSEG0_BASE;
    if (phys + oh->SizeOfImage > LOADER_FILEBUF_PHYS)
        OslFatal(lb, "APEXKRNL.EXE: image too large");

    /* map the image: headers, then every section; .bss is zero-filled */
    memset_((void *)phys, 0, oh->SizeOfImage);
    memcpy_((void *)phys, file, oh->SizeOfHeaders);
    PE_SECTION_HEADER *sec = (PE_SECTION_HEADER *)((u8 *)oh + fh->SizeOfOptionalHeader);
    for (u32 i = 0; i < fh->NumberOfSections; i++) {
        u32 n = sec[i].SizeOfRawData;
        if (sec[i].VirtualSize && sec[i].VirtualSize < n)
            n = sec[i].VirtualSize;
        if (n && sec[i].PointerToRawData)
            memcpy_((void *)(phys + sec[i].VirtualAddress), file + sec[i].PointerToRawData, n);
    }

    lb->KernelPhysicalBase = phys;
    lb->KernelImageBase = imageBase;
    lb->KernelImageSize = oh->SizeOfImage;
    lb->KernelEntry = imageBase + oh->AddressOfEntryPoint;

    u32 high = 0;
    for (u32 i = 0; i < lb->ModuleCount; i++) {
        u32 end = lb->Modules[i].PhysicalBase + lb->Modules[i].Size;
        if (end > high) high = end;
    }
    lb->HighestPhysicalUsed = (high + 0xFFF) & ~0xFFFu;

    serial_puts("APXLDR: kernel mapped at ");
    serial_hex(lb->KernelImageBase);
    serial_puts(" entry ");
    serial_hex(lb->KernelEntry);
    serial_puts(", framebuffer ");
    serial_hex(lb->Framebuffer.PhysicalBase);
    serial_puts("\r\n");

    u32 entry = lb->KernelEntry;
    u32 lbva = (u32)lb + KSEG0_BASE;
    u32 stack = LOADER_STACK_PHYS + KSEG0_BASE;

    if (amd64) {
        /*
         * Long mode, 2 MB pages (the kernel's memory manager builds the real tables):
         *   0x00000000 - 0x3FFFFFFF                identity (so this code keeps running)
         *   0x80000000 - 0xBFFFFFFF                -> physical 0 - 1 GB (KSEG0)
         *   0xFFFFFFFF80000000 - 0xFFFFFFFFBFFFFFFF -> physical 0 - 1 GB (where the kernel is linked)
         */
        u32 *pml4 = (u32 *)LOADER_PAGEDIR_PHYS, *pdptLo = pml4 + 1024, *pdptHi = pml4 + 2048;
        u32 *pd0 = pml4 + 3072, *pd2 = pml4 + 4096;
        memset_(pml4, 0, 5 * 4096);
        for (u32 i = 0; i < 512; i++) {
            pd0[2 * i] = (i << 21) | 0x83;
            pd2[2 * i] = (i << 21) | 0x83;
        }
        pdptLo[0] = (u32)pd0 | 3;
        pdptLo[2 * 2] = (u32)pd2 | 3;
        pdptHi[2 * 510] = (u32)pd2 | 3;
        pml4[0] = (u32)pdptLo | 3;
        pml4[2 * 511] = (u32)pdptHi | 3;

        static const unsigned long long gdt64[3] = {
            0, 0x00AF9A000000FFFFull /* 64-bit code */, 0x00CF92000000FFFFull /* data */
        };
        static struct { u16 limit; u32 base; } __attribute__((packed)) gdtr;
        gdtr.limit = sizeof(gdt64) - 1;
        gdtr.base = (u32)gdt64;
        __asm__ volatile(
            "mov %%cr4, %%eax\n\t"
            "or  $0x30, %%eax\n\t"            /* CR4.PAE | CR4.PSE */
            "mov %%eax, %%cr4\n\t"
            "mov $%c0, %%eax\n\t"
            "mov %%eax, %%cr3\n\t"
            "mov $0xC0000080, %%ecx\n\t"      /* EFER.LME */
            "rdmsr\n\t"
            "or  $0x100, %%eax\n\t"
            "wrmsr\n\t"
            "mov %%cr0, %%eax\n\t"
            "or  $0x80010000, %%eax\n\t"      /* CR0.PG | CR0.WP: now in long mode */
            "mov %%eax, %%cr0\n\t"
            "lgdt %1\n\t"
            "ljmp $0x08, $1f\n"
            ".code64\n"
            "1:\n\t"
            "mov $0x10, %%eax\n\t"
            "mov %%eax, %%ds\n\t"
            "mov %%eax, %%es\n\t"
            "mov %%eax, %%ss\n\t"
            "movslq %%edi, %%rdx\n\t"         /* the entry, in the top 2 GB */
            "mov %%esi, %%edi\n\t"            /* KiSystemStartup(LoaderBlock) */
            "mov %%ebx, %%esp\n\t"
            "xor %%ebp, %%ebp\n\t"
            "jmp *%%rdx\n\t"
            ".code32\n"
            :
            : "i"(LOADER_PAGEDIR_PHYS), "m"(gdtr), "S"(lbva), "b"(stack), "D"(entry)
            : "eax", "ecx", "edx", "memory");
        for (;;) { }
    }

    /*
     * Boot page directory (4 MB pages):
     *   0x00000000 - 0x00FFFFFF  identity  (so this code keeps running)
     *   0x80000000 - 0x8FFFFFFF  -> physical 0 - 256 MB  (KSEG0)
     * The kernel's memory manager builds the real address space.
     */
    u32 *pd = (u32 *)LOADER_PAGEDIR_PHYS;
    memset_(pd, 0, 4096);
    for (u32 i = 0; i < 4; i++)
        pd[i] = (i << 22) | 0x83;
    for (u32 i = 0; i < 64; i++)
        pd[512 + i] = (i << 22) | 0x83;

    __asm__ volatile(
        "mov %%cr4, %%eax\n\t"
        "or  $0x10, %%eax\n\t"          /* CR4.PSE */
        "mov %%eax, %%cr4\n\t"
        "mov %0, %%cr3\n\t"
        "mov %%cr0, %%eax\n\t"
        "or  $0x80010000, %%eax\n\t"    /* CR0.PG | CR0.WP */
        "mov %%eax, %%cr0\n\t"
        "mov %2, %%esp\n\t"
        "push %1\n\t"                   /* KiSystemStartup(LoaderBlock) */
        "push $0\n\t"                   /* fake return address */
        "jmp *%3\n\t"
        :
        : "r"(LOADER_PAGEDIR_PHYS), "r"(lbva), "r"(stack), "r"(entry)
        : "eax", "memory");
    for (;;) { }
}
