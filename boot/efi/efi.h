/*
 * efi.h - the little of UEFI the ApexOS boot manager uses (UEFI 2.x), for both GRUBX64.EFI (x86-64)
 * and BOOTIA32.EFI (32-bit firmware). Written from the specification; field order matters.
 */
#ifndef APX_EFI_H
#define APX_EFI_H

typedef unsigned char      UINT8;
typedef unsigned short     UINT16;
typedef unsigned int       UINT32;
typedef unsigned long long UINT64;
typedef unsigned long      UINTN;          /* 32 or 64 bits, like the firmware */
typedef UINT16             CHAR16;
typedef UINT8              BOOLEAN;
typedef void               VOID;
typedef UINTN              EFI_STATUS;
typedef VOID              *EFI_HANDLE;
typedef VOID              *EFI_EVENT;
typedef UINT64             EFI_PHYSICAL_ADDRESS;

#ifdef __x86_64__
#define EFIAPI __attribute__((ms_abi))
#else
#define EFIAPI
#endif

#define EFI_ERR(x)          ((EFI_STATUS)(x) | ((EFI_STATUS)1 << (sizeof(UINTN) * 8 - 1)))
#define EFI_SUCCESS         0
#define EFI_BUFFER_TOO_SMALL EFI_ERR(5)
#define EFI_NOT_FOUND       EFI_ERR(14)
#define EFI_ERROR(s)        ((INTN_)(s) < 0)
typedef long INTN_;

typedef struct { UINT32 Data1; UINT16 Data2, Data3; UINT8 Data4[8]; } EFI_GUID;

typedef struct {
    UINT64 Signature;
    UINT32 Revision, HeaderSize, CRC32, Reserved;
} EFI_TABLE_HEADER;

/* ---- text */
typedef struct { UINT16 ScanCode; CHAR16 UnicodeChar; } EFI_INPUT_KEY;
typedef struct _SIMPLE_INPUT {
    EFI_STATUS (EFIAPI *Reset)(struct _SIMPLE_INPUT *This, BOOLEAN Ext);
    EFI_STATUS (EFIAPI *ReadKeyStroke)(struct _SIMPLE_INPUT *This, EFI_INPUT_KEY *Key);
    EFI_EVENT WaitForKey;
} SIMPLE_INPUT;
#define SCAN_UP   0x01
#define SCAN_DOWN 0x02
#define SCAN_F8   0x12

typedef struct _SIMPLE_TEXT_OUTPUT {
    EFI_STATUS (EFIAPI *Reset)(struct _SIMPLE_TEXT_OUTPUT *This, BOOLEAN Ext);
    EFI_STATUS (EFIAPI *OutputString)(struct _SIMPLE_TEXT_OUTPUT *This, const CHAR16 *Str);
    EFI_STATUS (EFIAPI *TestString)(struct _SIMPLE_TEXT_OUTPUT *This, const CHAR16 *Str);
    EFI_STATUS (EFIAPI *QueryMode)(struct _SIMPLE_TEXT_OUTPUT *This, UINTN Mode, UINTN *Cols, UINTN *Rows);
    EFI_STATUS (EFIAPI *SetMode)(struct _SIMPLE_TEXT_OUTPUT *This, UINTN Mode);
    EFI_STATUS (EFIAPI *SetAttribute)(struct _SIMPLE_TEXT_OUTPUT *This, UINTN Attr);
    EFI_STATUS (EFIAPI *ClearScreen)(struct _SIMPLE_TEXT_OUTPUT *This);
    EFI_STATUS (EFIAPI *SetCursorPosition)(struct _SIMPLE_TEXT_OUTPUT *This, UINTN Col, UINTN Row);
    EFI_STATUS (EFIAPI *EnableCursor)(struct _SIMPLE_TEXT_OUTPUT *This, BOOLEAN On);
    VOID *Mode;
} SIMPLE_TEXT_OUTPUT;

/* ---- memory */
typedef enum { AllocateAnyPages, AllocateMaxAddress, AllocateAddress } EFI_ALLOCATE_TYPE;
enum { EfiReservedMemoryType, EfiLoaderCode, EfiLoaderData, EfiBootServicesCode, EfiBootServicesData,
       EfiRuntimeServicesCode, EfiRuntimeServicesData, EfiConventionalMemory, EfiUnusableMemory,
       EfiACPIReclaimMemory, EfiACPIMemoryNVS, EfiMemoryMappedIO, EfiMemoryMappedIOPortSpace, EfiPalCode,
       EfiPersistentMemory };
typedef struct {
    UINT32 Type, Pad;
    EFI_PHYSICAL_ADDRESS PhysicalStart;
    UINT64 VirtualStart, NumberOfPages, Attribute;
} EFI_MEMORY_DESCRIPTOR;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    VOID *RaiseTPL, *RestoreTPL;
    EFI_STATUS (EFIAPI *AllocatePages)(EFI_ALLOCATE_TYPE Type, UINTN MemType, UINTN Pages, EFI_PHYSICAL_ADDRESS *Mem);
    EFI_STATUS (EFIAPI *FreePages)(EFI_PHYSICAL_ADDRESS Mem, UINTN Pages);
    EFI_STATUS (EFIAPI *GetMemoryMap)(UINTN *Size, EFI_MEMORY_DESCRIPTOR *Map, UINTN *Key, UINTN *DescSize, UINT32 *DescVersion);
    EFI_STATUS (EFIAPI *AllocatePool)(UINTN MemType, UINTN Size, VOID **Buf);
    EFI_STATUS (EFIAPI *FreePool)(VOID *Buf);
    VOID *CreateEvent, *SetTimer;
    EFI_STATUS (EFIAPI *WaitForEvent)(UINTN Count, EFI_EVENT *Events, UINTN *Index);
    VOID *SignalEvent, *CloseEvent;
    EFI_STATUS (EFIAPI *CheckEvent)(EFI_EVENT Event);
    VOID *InstallProtocolInterface, *ReinstallProtocolInterface, *UninstallProtocolInterface;
    EFI_STATUS (EFIAPI *HandleProtocol)(EFI_HANDLE H, EFI_GUID *Proto, VOID **If);
    VOID *Reserved, *RegisterProtocolNotify;
    EFI_STATUS (EFIAPI *LocateHandle)(UINTN SearchType, EFI_GUID *Proto, VOID *Key, UINTN *Size, EFI_HANDLE *Buf);
    EFI_STATUS (EFIAPI *LocateDevicePath)(EFI_GUID *Proto, VOID **Path, EFI_HANDLE *Device);
    VOID *InstallConfigurationTable;
    EFI_STATUS (EFIAPI *LoadImage)(BOOLEAN Boot, EFI_HANDLE Parent, VOID *Path, VOID *Src, UINTN Size, EFI_HANDLE *Image);
    EFI_STATUS (EFIAPI *StartImage)(EFI_HANDLE Image, UINTN *ExitDataSize, CHAR16 **ExitData);
    VOID *Exit, *UnloadImage;
    EFI_STATUS (EFIAPI *ExitBootServices)(EFI_HANDLE Image, UINTN MapKey);
    VOID *GetNextMonotonicCount;
    EFI_STATUS (EFIAPI *Stall)(UINTN Microseconds);
    EFI_STATUS (EFIAPI *SetWatchdogTimer)(UINTN Timeout, UINT64 Code, UINTN Size, CHAR16 *Data);
} EFI_BOOT_SERVICES;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    VOID *GetTime, *SetTime, *GetWakeupTime, *SetWakeupTime, *SetVirtualAddressMap, *ConvertPointer;
    EFI_STATUS (EFIAPI *GetVariable)(const CHAR16 *Name, EFI_GUID *Vendor, UINT32 *Attr, UINTN *Size, VOID *Data);
} EFI_RUNTIME_SERVICES;

typedef struct { EFI_GUID Guid; VOID *Table; } EFI_CONFIGURATION_TABLE;

typedef struct {
    EFI_TABLE_HEADER Hdr;
    CHAR16 *FirmwareVendor;
    UINT32 FirmwareRevision;
    EFI_HANDLE ConsoleInHandle;
    SIMPLE_INPUT *ConIn;
    EFI_HANDLE ConsoleOutHandle;
    SIMPLE_TEXT_OUTPUT *ConOut;
    EFI_HANDLE StandardErrorHandle;
    SIMPLE_TEXT_OUTPUT *StdErr;
    EFI_RUNTIME_SERVICES *RuntimeServices;
    EFI_BOOT_SERVICES *BootServices;
    UINTN NumberOfTableEntries;
    EFI_CONFIGURATION_TABLE *ConfigurationTable;
} EFI_SYSTEM_TABLE;

/* ---- protocols */
typedef struct {
    UINT32 Revision;
    EFI_HANDLE ParentHandle;
    EFI_SYSTEM_TABLE *SystemTable;
    EFI_HANDLE DeviceHandle;
    VOID *FilePath;
    VOID *Reserved;
    UINT32 LoadOptionsSize;
    VOID *LoadOptions;
    VOID *ImageBase;
    UINT64 ImageSize;
} EFI_LOADED_IMAGE;

typedef struct {
    UINT32 MediaId;
    BOOLEAN RemovableMedia, MediaPresent, LogicalPartition, ReadOnly, WriteCaching;
    UINT32 BlockSize, IoAlign;
    UINT64 LastBlock;
} EFI_BLOCK_IO_MEDIA;

typedef struct _EFI_BLOCK_IO {
    UINT64 Revision;
    EFI_BLOCK_IO_MEDIA *Media;
    EFI_STATUS (EFIAPI *Reset)(struct _EFI_BLOCK_IO *This, BOOLEAN Ext);
    EFI_STATUS (EFIAPI *ReadBlocks)(struct _EFI_BLOCK_IO *This, UINT32 MediaId, UINT64 Lba, UINTN Size, VOID *Buf);
} EFI_BLOCK_IO;

typedef struct _EFI_FILE {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *Open)(struct _EFI_FILE *This, struct _EFI_FILE **New, const CHAR16 *Name, UINT64 Mode, UINT64 Attr);
    EFI_STATUS (EFIAPI *Close)(struct _EFI_FILE *This);
    VOID *Delete;
    EFI_STATUS (EFIAPI *Read)(struct _EFI_FILE *This, UINTN *Size, VOID *Buf);
    VOID *Write, *GetPosition, *SetPosition;
    EFI_STATUS (EFIAPI *GetInfo)(struct _EFI_FILE *This, EFI_GUID *Type, UINTN *Size, VOID *Buf);
} EFI_FILE;

typedef struct _EFI_SIMPLE_FILE_SYSTEM {
    UINT64 Revision;
    EFI_STATUS (EFIAPI *OpenVolume)(struct _EFI_SIMPLE_FILE_SYSTEM *This, EFI_FILE **Root);
} EFI_SIMPLE_FILE_SYSTEM;

typedef struct {
    UINT64 Size, FileSize, PhysicalSize;
    UINT8 Times[48];
    UINT64 Attribute;
    CHAR16 FileName[1];
} EFI_FILE_INFO;

typedef struct {
    UINT32 Version, HorizontalResolution, VerticalResolution, PixelFormat;
    UINT32 RedMask, GreenMask, BlueMask, ReservedMask;
    UINT32 PixelsPerScanLine;
} EFI_GOP_MODE_INFO;
typedef struct {
    UINT32 MaxMode, Mode;
    EFI_GOP_MODE_INFO *Info;
    UINTN SizeOfInfo;
    EFI_PHYSICAL_ADDRESS FrameBufferBase;
    UINTN FrameBufferSize;
} EFI_GOP_MODE;
typedef struct _EFI_GOP {
    EFI_STATUS (EFIAPI *QueryMode)(struct _EFI_GOP *This, UINT32 Mode, UINTN *Size, EFI_GOP_MODE_INFO **Info);
    EFI_STATUS (EFIAPI *SetMode)(struct _EFI_GOP *This, UINT32 Mode);
    VOID *Blt;
    EFI_GOP_MODE *Mode;
} EFI_GOP;

typedef struct { UINT32 SizeOfEdid; UINT8 *Edid; } EFI_EDID;

typedef struct { UINT8 Type, SubType; UINT8 Length[2]; } EFI_DEVICE_PATH;

#define ByProtocol 2

#endif
