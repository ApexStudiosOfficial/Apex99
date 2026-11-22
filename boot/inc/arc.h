/*
 * arc.h - ApexOS loader <-> kernel interface.
 *
 * APXLDR fills in a LOADER_PARAMETER_BLOCK and hands it to the kernel
 * entry point (KiSystemStartup), in the same spirit as NT's
 * LOADER_PARAMETER_BLOCK built by NTLDR/winload.
 *
 * The block lives at physical LOADER_BLOCK_PHYS. The 16-bit stub writes
 * the memory map, framebuffer and module fields at fixed offsets, so the
 * layout below is frozen; the static asserts keep C and asm in sync.
 */
#ifndef _ARC_H_
#define _ARC_H_

#define LOADER_BLOCK_MAGIC      0x42585041u   /* 'APXB' */
#define LOADER_BLOCK_PHYS       0x00022000u
#define LOADER_STACK_PHYS       0x00090000u
#define LOADER_PAGEDIR_PHYS     0x00060000u   /* not 0x30000: SMM firmware may lock 0x30000-0x4FFFF (the default SMBASE) */
#define LOADER_FILEBUF_PHYS     0x01000000u   /* 16 MB (was 8 MB until Milestone 35) */
#define KSEG0_BASE              0x80000000u

#define LOADER_MAX_MEMDESC      64
#define LOADER_MAX_MODULES      16

typedef unsigned char       LUCHAR;
typedef unsigned short      LUSHORT;
typedef unsigned int        LULONG;
typedef unsigned long long  LULONGLONG;

#pragma pack(push, 1)

typedef struct _BOOT_MEMORY_DESCRIPTOR {     /* identical to an E820 entry */
    LULONGLONG BaseAddress;
    LULONGLONG Length;
    LULONG     Type;                           /* 1 = usable RAM */
    LULONG     ExtendedAttributes;
} BOOT_MEMORY_DESCRIPTOR;

typedef struct _BOOT_FRAMEBUFFER {
    LULONG  PhysicalBase;
    LULONG  Width;
    LULONG  Height;
    LULONG  Pitch;
    LULONG  BitsPerPixel;
    LUCHAR  RedPosition, RedSize;
    LUCHAR  GreenPosition, GreenSize;
    LUCHAR  BluePosition, BlueSize;
    LUSHORT Reserved;
    LULONG  VbeMode;
} BOOT_FRAMEBUFFER;

typedef struct _BOOT_MODULE {
    char    Name[40];                          /* e.g. "\APEX\SYSTEM32\APEXKRNL.EXE" */
    LULONG  PhysicalBase;
    LULONG  Size;
} BOOT_MODULE;

typedef struct _LOADER_PARAMETER_BLOCK {
    LULONG  Magic;                             /*   0 */
    LULONG  Size;                              /*   4 */
    LULONG  KernelPhysicalBase;                /*   8 */
    LULONG  KernelImageBase;                   /*  12 */
    LULONG  KernelImageSize;                   /*  16 */
    LULONG  KernelEntry;                       /*  20 */
    LULONG  BootDrive;                         /*  24 */
    LULONG  HighestPhysicalUsed;               /*  28 */
    BOOT_FRAMEBUFFER Framebuffer;              /*  32 */
    LULONG  MemoryDescriptorCount;             /*  64 */
    LULONG  BootOptions;                       /*  68: boot menu choice 1..5 */
    BOOT_MEMORY_DESCRIPTOR MemoryDescriptors[LOADER_MAX_MEMDESC];   /*  72 */
    LULONG  ModuleCount;                       /* 1608 */
    LULONG  BootMedia;                         /* 1612: 1 = disc, 2 = hard disk */
    BOOT_MODULE Modules[LOADER_MAX_MODULES];   /* 1616 */
    char    CommandLine[128];                  /* 2384 */
} LOADER_PARAMETER_BLOCK, *PLOADER_PARAMETER_BLOCK;

/*
 * Milestone 35: the screen modes the firmware offers (VBE's or GOP's), for Display settings on a PC
 * where the resolution can only change at start-up; and the monitor's own size from its EDID.
 * In the same page as the block, at LOADER_VMODES_PHYS. Display settings writes the one chosen to
 * EDITION.INI as "Resolution=WxH", which both boot managers prefer.
 */
#define LOADER_VMODES_PHYS      (LOADER_BLOCK_PHYS + 3072)
#define LOADER_VMODES_MAGIC     0x444F4D56u   /* 'VMOD' */
typedef struct _BOOT_VIDEO_MODES {
    LULONG  Magic;
    LULONG  Count;
    LUSHORT EdidWidth, EdidHeight;             /* 0 when the monitor didn't say */
    struct { LUSHORT Width, Height; } Modes[64];
    LUSHORT SavedWidth, SavedHeight;           /* EDITION.INI's Resolution=, as the boot manager read it */
} BOOT_VIDEO_MODES;

/*
 * Milestone 35: started through UEFI (boot/efi/efildr.c). The UEFI boot manager left boot services
 * and entered APXLDR as if the BIOS had, with this page filled in: where the firmware's ACPI tables
 * are (there is no BIOS area to search) and what GOP said about the screen. Magic 0 on a BIOS start.
 */
#define LOADER_EFI_PHYS         (LOADER_BLOCK_PHYS + 3584)
#define LOADER_EFI_MAGIC        0x31494645u   /* 'EFI1' */
typedef struct _BOOT_EFI_INFO {
    LULONG  Magic;
    LULONG  FirmwareBits;                      /* 32 or 64: BOOTIA32.EFI or GRUBX64.EFI */
    LULONGLONG Rsdp;                           /* physical address of the RSDP (ACPI 2.0 table if there was one) */
    LULONGLONG SystemTable;                    /* EFI_SYSTEM_TABLE (runtime services only after exit) */
    LULONG  SecureBoot;                        /* 1 when Secure Boot was on */
    LULONG  GopMode;
    char    FirmwareVendor[32];
} BOOT_EFI_INFO;

#pragma pack(pop)

_Static_assert(sizeof(BOOT_FRAMEBUFFER) == 32, "fb layout");
_Static_assert(__builtin_offsetof(LOADER_PARAMETER_BLOCK, MemoryDescriptors) == 72, "memdesc offset");
_Static_assert(__builtin_offsetof(LOADER_PARAMETER_BLOCK, ModuleCount) == 1608, "module offset");
_Static_assert(__builtin_offsetof(LOADER_PARAMETER_BLOCK, Modules) == 1616, "modules offset");
_Static_assert(sizeof(LOADER_PARAMETER_BLOCK) == 2512, "block size");

#endif
