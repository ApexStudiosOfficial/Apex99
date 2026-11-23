/*
 * io.h - I/O Manager: driver objects, device objects, IRPs.
 * A reduced but faithful version of the NT driver model: drivers have a
 * DriverEntry, fill in MajorFunction[] dispatch routines, create named
 * device objects under \Device, and talk to each other with IRPs.
 */
#ifndef _IO_H_
#define _IO_H_

/* major functions */
#define IRP_MJ_CREATE                   0x00
#define IRP_MJ_CLOSE                    0x02
#define IRP_MJ_READ                     0x03
#define IRP_MJ_WRITE                    0x04
#define IRP_MJ_QUERY_INFORMATION        0x05
#define IRP_MJ_SET_INFORMATION          0x06
#define IRP_MJ_FLUSH_BUFFERS            0x09
#define IRP_MJ_QUERY_VOLUME_INFORMATION 0x0A
#define IRP_MJ_DIRECTORY_CONTROL        0x0C
#define IRP_MJ_FILE_SYSTEM_CONTROL      0x0D
#define IRP_MJ_DEVICE_CONTROL           0x0E
#define IRP_MJ_INTERNAL_DEVICE_CONTROL  0x0F
#define IRP_MJ_SHUTDOWN                 0x10
#define IRP_MJ_CLEANUP                  0x12
#define IRP_MJ_MAXIMUM_FUNCTION         0x1B

#define IRP_MN_QUERY_DIRECTORY          0x01
#define IRP_MN_MOUNT_VOLUME             0x01
#define IRP_MN_USER_FS_REQUEST          0x00     /* ZwFsControlFile (Milestone 38) */

/* device types */
#define FILE_DEVICE_BEEP        0x01
#define FILE_DEVICE_CD_ROM      0x02
#define FILE_DEVICE_CD_ROM_FILE_SYSTEM 0x03
#define FILE_DEVICE_DISK_FILE_SYSTEM   0x08
#define FILE_DEVICE_DISK        0x07
#define FILE_DEVICE_KEYBOARD    0x0B
#define FILE_DEVICE_MOUSE       0x0F
#define FILE_DEVICE_NULL        0x15
#define FILE_DEVICE_SOUND       0x1D
#define FILE_DEVICE_VIDEO       0x23
#define FILE_DEVICE_BUS_EXTENDER 0x2A
#define FILE_DEVICE_UNKNOWN     0x22

#define METHOD_BUFFERED     0
#define METHOD_NEITHER      3
#define FILE_ANY_ACCESS     0
#define CTL_CODE(DeviceType, Function, Method, Access) \
    (((DeviceType) << 16) | ((Access) << 14) | ((Function) << 2) | (Method))

#define DO_BUFFERED_IO      0x00000004
#define DO_DEVICE_INITIALIZING 0x00000080

#define IO_NO_INCREMENT     0
#define IO_KEYBOARD_INCREMENT 6
#define IO_MOUSE_INCREMENT  6
#define IO_SOUND_INCREMENT  8

typedef struct _IO_STATUS_BLOCK {
    NTSTATUS Status;
    ULONG_PTR Information;
} IO_STATUS_BLOCK, *PIO_STATUS_BLOCK;

typedef struct _DRIVER_OBJECT *PDRIVER_OBJECT;
typedef struct _DEVICE_OBJECT *PDEVICE_OBJECT;
typedef struct _IRP *PIRP;

typedef NTSTATUS (*PDRIVER_INITIALIZE)(PDRIVER_OBJECT DriverObject, PUNICODE_STRING RegistryPath);
typedef NTSTATUS (*PDRIVER_DISPATCH)(PDEVICE_OBJECT DeviceObject, PIRP Irp);
typedef VOID     (*PDRIVER_UNLOAD)(PDRIVER_OBJECT DriverObject);
typedef VOID     (*PDRIVER_CANCEL)(PDEVICE_OBJECT DeviceObject, PIRP Irp);

typedef struct _DRIVER_OBJECT {
    CSHORT Type;
    CSHORT Size;
    PDEVICE_OBJECT DeviceObject;
    ULONG Flags;
    UNICODE_STRING DriverName;
    PDRIVER_INITIALIZE DriverInit;
    PDRIVER_UNLOAD DriverUnload;
    PDRIVER_DISPATCH MajorFunction[IRP_MJ_MAXIMUM_FUNCTION + 1];
    PVOID DriverExtension;
    CHAR Description[48];
} DRIVER_OBJECT;

typedef struct _VPB {
    struct _DEVICE_OBJECT *DeviceObject;    /* file system volume device, once mounted */
    struct _DEVICE_OBJECT *RealDevice;      /* the disk/CD/partition device */
    ULONG Flags;
    ULONG SerialNumber;
    WCHAR VolumeLabel[32];
} VPB, *PVPB;
#define VPB_MOUNTED     0x0001

#define FILE_REMOVABLE_MEDIA    0x00000001
#define FILE_FLOPPY_DISKETTE    0x00000004
#define FILE_REMOTE_DEVICE      0x00000010
#define FILE_READ_ONLY_DEVICE   0x00000002
#define FILE_DISK_FS_MEDIA      0x00010000      /* a CD drive whose medium holds a disk file system (the USB drive's FAT32 files, Milestone 24) */

typedef struct _DEVICE_OBJECT {
    CSHORT Type;
    USHORT Size;
    LONG ReferenceCount;
    PDRIVER_OBJECT DriverObject;
    PDEVICE_OBJECT NextDevice;
    PDEVICE_OBJECT AttachedDevice;
    ULONG Flags;
    ULONG Characteristics;
    PVOID DeviceExtension;
    ULONG DeviceType;
    CCHAR StackSize;
    CHAR Description[48];
    PVPB Vpb;                   /* storage devices that can hold a file system */
    ULONG SectorSize;
} DEVICE_OBJECT;

typedef struct _FILE_OBJECT {
    PDEVICE_OBJECT DeviceObject;    /* the real (storage) device */
    PVPB Vpb;
    PVOID FsContext;                /* file system per-file state */
    PVOID FsContext2;               /* file system per-open state */
    UNICODE_STRING FileName;        /* path relative to the volume, e.g. \Docs\a.txt */
    WCHAR FileNameBuffer[260];
    LARGE_INTEGER CurrentByteOffset;
    ULONG Flags;
    BOOLEAN DeletePending;
    BOOLEAN RawDevice;              /* opened the device itself (no file system) */
} FILE_OBJECT, *PFILE_OBJECT;

typedef struct _IO_STACK_LOCATION {
    UCHAR MajorFunction;
    UCHAR MinorFunction;
    UCHAR Flags;
    UCHAR Control;
    union {
        struct { ULONG Length; ULONG Key; LARGE_INTEGER ByteOffset; } Read;
        struct { ULONG Length; ULONG Key; LARGE_INTEGER ByteOffset; } Write;
        struct {
            ULONG OutputBufferLength;
            ULONG InputBufferLength;
            ULONG IoControlCode;
            PVOID Type3InputBuffer;
        } DeviceIoControl;
        struct { ULONG Options; ULONG FileAttributes; } Create;   /* Options: disposition << 24 | flags */
        struct { ULONG Length; ULONG FileInformationClass; ULONG FileIndex; UCHAR RestartScan, ReturnSingleEntry; } QueryDirectory;
        struct { ULONG Length; ULONG FileInformationClass; } QueryFile;
        struct { ULONG Length; ULONG FileInformationClass; } SetFile;
        struct { ULONG Length; ULONG FsInformationClass; } QueryVolume;
        struct { PVPB Vpb; PDEVICE_OBJECT DeviceObject; } MountVolume;
        struct { ULONG OutputBufferLength; ULONG InputBufferLength; ULONG FsControlCode; PVOID InputBuffer; } FileSystemControl;
        struct { PVOID Argument1, Argument2, Argument3, Argument4; } Others;
    } Parameters;
    PDEVICE_OBJECT DeviceObject;
    PFILE_OBJECT FileObject;
} IO_STACK_LOCATION, *PIO_STACK_LOCATION;

#define IRP_MAX_STACK 4

typedef struct _IRP {
    CSHORT Type;
    USHORT Size;
    IO_STATUS_BLOCK IoStatus;
    PIO_STATUS_BLOCK UserIosb;
    PKEVENT UserEvent;
    PVOID SystemBuffer;         /* input for IOCTLs, data buffer for read/write */
    PVOID UserBuffer;           /* output buffer for IOCTLs */
    LIST_ENTRY ListEntry;       /* for use by the current owner (driver queues) */
    PDRIVER_CANCEL CancelRoutine;
    BOOLEAN PendingReturned;
    BOOLEAN Cancel;
    CHAR StackCount;
    CHAR CurrentLocation;
    IO_STACK_LOCATION Stack[IRP_MAX_STACK];
} IRP;

FORCEINLINE PIO_STACK_LOCATION IoGetCurrentIrpStackLocation(PIRP Irp) { return &Irp->Stack[(int)Irp->CurrentLocation]; }
FORCEINLINE PIO_STACK_LOCATION IoGetNextIrpStackLocation(PIRP Irp) { return &Irp->Stack[(int)Irp->CurrentLocation - 1]; }
FORCEINLINE VOID IoMarkIrpPending(PIRP Irp) { Irp->PendingReturned = TRUE; }

extern POBJECT_TYPE IoDriverObjectType;
extern POBJECT_TYPE IoDeviceObjectType;

VOID     IoInitSystem(VOID (*Progress)(PCSTR Text));
NTSTATUS IoCreateDriver(PCWSTR DriverName, PDRIVER_INITIALIZE InitRoutine, PCSTR Description);
NTSTATUS IoCreateDevice(PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PCWSTR DeviceName,
                        ULONG DeviceType, ULONG Characteristics, BOOLEAN Exclusive,
                        PDEVICE_OBJECT *DeviceObject);
VOID     IoDeleteDevice(PDEVICE_OBJECT DeviceObject);
NTSTATUS IoGetDeviceObjectPointer(PCWSTR Name, PDEVICE_OBJECT *DeviceObject);

PIRP     IoAllocateIrp(CCHAR StackSize);
VOID     IoFreeIrp(PIRP Irp);
NTSTATUS IoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp);
VOID     IoCompleteRequest(PIRP Irp, CCHAR PriorityBoost);
PIRP     IoBuildDeviceIoControlRequest(ULONG IoControlCode, PDEVICE_OBJECT DeviceObject,
                                       PVOID InputBuffer, ULONG InputBufferLength,
                                       PVOID OutputBuffer, ULONG OutputBufferLength,
                                       BOOLEAN InternalDeviceIoControl, PKEVENT Event,
                                       PIO_STATUS_BLOCK IoStatusBlock);
PIRP     IoBuildSynchronousFsdRequest(ULONG MajorFunction, PDEVICE_OBJECT DeviceObject,
                                      PVOID Buffer, ULONG Length, PLARGE_INTEGER StartingOffset,
                                      PKEVENT Event, PIO_STATUS_BLOCK IoStatusBlock);
/* convenience: build, send and wait for a synchronous IOCTL */
NTSTATUS IoSyncDeviceControl(PDEVICE_OBJECT DeviceObject, ULONG IoControlCode,
                             PVOID InputBuffer, ULONG InputLength,
                             PVOID OutputBuffer, ULONG OutputLength, PULONG_PTR Information);

/* ================================================================ files */
typedef PVOID HANDLE, *PHANDLE;

/* create dispositions and options (NtCreateFile values) */
#define FILE_SUPERSEDE          0
#define FILE_OPEN               1
#define FILE_CREATE             2
#define FILE_OPEN_IF            3
#define FILE_OVERWRITE          4
#define FILE_OVERWRITE_IF       5
#define FILE_DIRECTORY_FILE     0x00000001
#define FILE_NON_DIRECTORY_FILE 0x00000040
#define FILE_OPEN_RAW_DEVICE    0x00800000     /* ApexOS: open the device itself, no file system */
#define FILE_OPENED             1
#define FILE_CREATED            2
#define FILE_OVERWRITTEN        3

#define FILE_ATTRIBUTE_READONLY     0x01
#define FILE_ATTRIBUTE_HIDDEN       0x02
#define FILE_ATTRIBUTE_SYSTEM       0x04
#define FILE_ATTRIBUTE_DIRECTORY    0x10
#define FILE_ATTRIBUTE_ARCHIVE      0x20
#define FILE_ATTRIBUTE_NORMAL       0x80

typedef enum _FILE_INFORMATION_CLASS {
    FileDirectoryInformation = 1,
    FileBasicInformation = 4,
    FileStandardInformation = 5,
    FileRenameInformation = 10,
    FileDispositionInformation = 13,
    FilePositionInformation = 14,
    FileEndOfFileInformation = 20,
} FILE_INFORMATION_CLASS;

typedef enum _FS_INFORMATION_CLASS {
    FileFsVolumeInformation = 1,
    FileFsSizeInformation = 3,
    FileFsAttributeInformation = 5,
} FS_INFORMATION_CLASS;

typedef struct _FILE_DIRECTORY_INFORMATION {
    ULONG NextEntryOffset;
    ULONG FileIndex;
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    LARGE_INTEGER EndOfFile, AllocationSize;
    ULONG FileAttributes;
    ULONG FileNameLength;           /* bytes */
    WCHAR FileName[1];
} FILE_DIRECTORY_INFORMATION, *PFILE_DIRECTORY_INFORMATION;

typedef struct _FILE_BASIC_INFORMATION {
    LARGE_INTEGER CreationTime, LastAccessTime, LastWriteTime, ChangeTime;
    ULONG FileAttributes;
} FILE_BASIC_INFORMATION;

typedef struct _FILE_STANDARD_INFORMATION {
    LARGE_INTEGER AllocationSize, EndOfFile;
    ULONG NumberOfLinks;
    BOOLEAN DeletePending, Directory;
} FILE_STANDARD_INFORMATION;

typedef struct _FILE_DISPOSITION_INFORMATION { BOOLEAN DeleteFile; } FILE_DISPOSITION_INFORMATION;
typedef struct _FILE_POSITION_INFORMATION { LARGE_INTEGER CurrentByteOffset; } FILE_POSITION_INFORMATION;
typedef struct _FILE_END_OF_FILE_INFORMATION { LARGE_INTEGER EndOfFile; } FILE_END_OF_FILE_INFORMATION;
typedef struct _FILE_RENAME_INFORMATION {
    BOOLEAN ReplaceIfExists;
    HANDLE RootDirectory;
    ULONG FileNameLength;           /* bytes; a new name in the same folder */
    WCHAR FileName[1];
} FILE_RENAME_INFORMATION;

typedef struct _FILE_FS_VOLUME_INFORMATION {
    LARGE_INTEGER VolumeCreationTime;
    ULONG VolumeSerialNumber;
    ULONG VolumeLabelLength;
    BOOLEAN SupportsObjects;
    WCHAR VolumeLabel[32];
} FILE_FS_VOLUME_INFORMATION;

typedef struct _FILE_FS_SIZE_INFORMATION {
    LARGE_INTEGER TotalAllocationUnits;
    LARGE_INTEGER AvailableAllocationUnits;
    ULONG SectorsPerAllocationUnit;
    ULONG BytesPerSector;
} FILE_FS_SIZE_INFORMATION;

typedef struct _FILE_FS_ATTRIBUTE_INFORMATION {
    ULONG FileSystemAttributes;
    LONG MaximumComponentNameLength;
    ULONG FileSystemNameLength;
    WCHAR FileSystemName[16];
} FILE_FS_ATTRIBUTE_INFORMATION;
#define FILE_READ_ONLY_VOLUME       0x00080000
#define FILE_CASE_PRESERVED_NAMES   0x00000002
#define FILE_UNICODE_ON_DISK        0x00000004

extern POBJECT_TYPE IoFileObjectType;

NTSTATUS IoRegisterFileSystem(PDEVICE_OBJECT FsControlDevice);
NTSTATUS IoCreateFileObject(PCWSTR Path, ULONG Disposition, ULONG Options, ULONG Attributes,
                            PFILE_OBJECT *FileObject, PULONG_PTR Information);
PVPB     IoAllocateVpb(PDEVICE_OBJECT RealDevice);
NTSTATUS IoVerifyVolume(PDEVICE_OBJECT RealDevice);   /* mount if not mounted */
NTSTATUS IoAssignDriveLetter(WCHAR Letter, PCWSTR DeviceName);
NTSTATUS IoDeleteDriveLetter(WCHAR Letter);

/* synchronous sector I/O against a storage device (bypasses the cache) */
NTSTATUS IoReadWriteDevice(PDEVICE_OBJECT Device, BOOLEAN Write, ULONGLONG Offset, PVOID Buffer, ULONG Length);

/* block cache (the Cc layer): sector-aligned, write-through */
NTSTATUS CcReadDevice(PDEVICE_OBJECT Device, ULONGLONG Offset, PVOID Buffer, ULONG Length);
NTSTATUS CcWriteDevice(PDEVICE_OBJECT Device, ULONGLONG Offset, PVOID Buffer, ULONG Length);
VOID     CcPurgeDevice(PDEVICE_OBJECT Device);

/* kernel-mode file API (the Zw routines) */
NTSTATUS ZwCreateFile(PHANDLE FileHandle, PCWSTR Path, ULONG Disposition, ULONG Options,
                      ULONG Attributes, PIO_STATUS_BLOCK IoStatus);
NTSTATUS ZwOpenFile(PHANDLE FileHandle, PCWSTR Path, ULONG Options);
NTSTATUS ZwReadFile(HANDLE FileHandle, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG BytesRead);
NTSTATUS ZwWriteFile(HANDLE FileHandle, PVOID Buffer, ULONG Length, PLARGE_INTEGER ByteOffset, PULONG BytesWritten);
NTSTATUS ZwQueryDirectoryFile(HANDLE FileHandle, PVOID Buffer, ULONG Length, BOOLEAN ReturnSingleEntry,
                              BOOLEAN RestartScan, PULONG BytesReturned);
NTSTATUS ZwQueryInformationFile(HANDLE FileHandle, PVOID Info, ULONG Length, FILE_INFORMATION_CLASS Class);
NTSTATUS ZwSetInformationFile(HANDLE FileHandle, PVOID Info, ULONG Length, FILE_INFORMATION_CLASS Class);
NTSTATUS ZwQueryVolumeInformationFile(HANDLE FileHandle, PVOID Info, ULONG Length, FS_INFORMATION_CLASS Class);
NTSTATUS ZwFlushBuffersFile(HANDLE FileHandle);
NTSTATUS ZwClose(HANDLE Handle);
NTSTATUS ZwDeleteFile(PCWSTR Path);
/* ApexOS helpers built on the above */
NTSTATUS IoReadWholeFile(PCWSTR Path, PVOID *Buffer, PULONG Size);    /* pool buffer, caller frees */
NTSTATUS IoWriteWholeFile(PCWSTR Path, PVOID Buffer, ULONG Size);

/* object handles */
NTSTATUS ObInsertHandle(PVOID Object, PHANDLE Handle);
NTSTATUS ObReferenceObjectByHandle(HANDLE Handle, POBJECT_TYPE Type, PVOID *Object);

/* ---- storage */
#define IOCTL_DISK_GET_LENGTH_INFO      CTL_CODE(FILE_DEVICE_DISK, 0x017, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_STORAGE_CHECK_VERIFY      CTL_CODE(0x2D /* IOCTL_STORAGE_BASE */, 0x0200, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_DISK_UPDATE_PROPERTIES    CTL_CODE(FILE_DEVICE_DISK, 0x050, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _STORAGE_DEVICE_SUMMARY {
    CHAR Model[44];
    ULONG Type;                     /* FILE_DEVICE_DISK or FILE_DEVICE_CD_ROM */
    ULONG Number;                   /* Harddisk N / CdRom N */
    ULONGLONG SizeBytes;
    ULONG SectorSize;
    UCHAR Channel, Slave, Lba48, Initialized;    /* Initialized: has a partition table */
    WCHAR DeviceName[40];
} STORAGE_DEVICE_SUMMARY;

ULONG    IoQueryStorageDevices(STORAGE_DEVICE_SUMMARY *Out, ULONG Max);
/* the drivers started at boot, and how each went (System Information) */
typedef struct _IO_DRIVER_INFO {
    CHAR Name[40], Description[64], Switch[24];
    UCHAR State;                    /* 0 not started, 1 running, 2 failed (Status), 3 turned off by Switch */
    NTSTATUS Status;
} IO_DRIVER_INFO;
ULONG    IoQueryBootDrivers(IO_DRIVER_INFO *Out, ULONG Max);
/* what's behind a drive letter (works for empty drives too) */
enum { DRIVE_KIND_NONE, DRIVE_KIND_FIXED, DRIVE_KIND_CDROM, DRIVE_KIND_FLOPPY, DRIVE_KIND_REMOVABLE, DRIVE_KIND_SHARED };
ULONG    IoQueryDriveKind(WCHAR Letter);
extern ULONG IoFloppyDriveCount;
extern ULONG IoDriveGeneration;                 /* bumped whenever a drive letter comes or goes */
WCHAR    IoFreeDriveLetter(WCHAR From);         /* first unused letter from From on, 0 if none */
/* a removable disk is either one big volume ("superfloppy") or partitioned: where's the volume? */
VOID     IoFindVolumeOnMedia(PUCHAR Sector0, ULONGLONG TotalSectors, PULONGLONG Start, PULONGLONG Count);
/* partition tables (Milestone 23): MBR primary and logical partitions, and GPT */
typedef NTSTATUS (*IO_READ_SECTORS)(PVOID Context, ULONGLONG Lba, ULONG Count, PVOID Buffer);   /* 512-byte sectors */
typedef struct _IO_PARTITION {
    ULONGLONG Start, Count;
    ULONG Slot;                     /* MBR: 1-4 primary, 5.. logical; GPT: the entry's number + 1 */
    UCHAR Type;                     /* the MBR type (GPT: 0x07 for basic data, 0x83 Linux) */
    BOOLEAN Active, Gpt;
} IO_PARTITION;
#define IO_MAX_PARTITIONS 16
ULONG    IoReadPartitions(IO_READ_SECTORS Read, PVOID Context, ULONGLONG TotalSectors, IO_PARTITION *Out, ULONG Max, PBOOLEAN Gpt);
/* a removable medium's volume: the first data partition, or the whole medium */
VOID     IoFindVolumeOnMediaEx(IO_READ_SECTORS Read, PVOID Context, ULONGLONG TotalSectors, PULONGLONG Start, PULONGLONG Count);
/* the medium in a removable drive was taken out or changed: forget what was cached and mounted */
VOID     IoMediaChanged(PDEVICE_OBJECT Device);
NTSTATUS IoInitializeDisk(ULONG DiskNumber, PCSTR VolumeLabel);    /* MBR + FAT32 + drive letter */
/* partitions (MBR primary partitions; atapi.c) */
typedef struct _DISK_PARTITION {
    ULONG Number;                   /* the slot in the partition table, 1..4 (\Device\HarddiskD\PartitionN) */
    UCHAR Type, Active;
    ULONGLONG StartLba, Sectors;
    WCHAR Letter;                   /* 0 = no drive letter */
    WCHAR DeviceName[40];           /* \Device\HarddiskVolumeN, empty if there's no volume for it */
} DISK_PARTITION;
typedef struct _DISK_LAYOUT {
    ULONG Disk;
    ULONGLONG Sectors;
    CHAR Model[44];
    BOOLEAN Initialized;            /* has a partition table */
    ULONG Count;
    DISK_PARTITION Partitions[16];  /* in the order they lie on the disk */
    BOOLEAN Gpt;                    /* a GPT disk (Milestone 23): its partitions are shown, not changed */
} DISK_LAYOUT;
NTSTATUS IoQueryDiskLayout(ULONG DiskNumber, DISK_LAYOUT *Out);
NTSTATUS IoCreatePartition(ULONG DiskNumber, ULONGLONG StartLba, ULONGLONG Sectors, PULONG Number);  /* gets a letter; not formatted */
NTSTATUS IoDeletePartition(ULONG DiskNumber, ULONG Number);
NTSTATUS IoFormatPartition(ULONG DiskNumber, ULONG Number, PCSTR Label);                            /* FAT32 */
/* Milestone 38: the file system to format with; IO_FS_EFI is FAT32 in an EFI system partition (type EF),
   which gets no drive letter when ApexOS starts from the hard disk (Setup's "System Reserved") */
enum { IO_FS_FAT32, IO_FS_EXFAT, IO_FS_NTFS, IO_FS_EFI };
NTSTATUS IoFormatPartitionEx(ULONG DiskNumber, ULONG Number, PCSTR Label, ULONG FileSystem);
NTSTATUS IoSetActivePartition(ULONG DiskNumber, ULONG Number);
VOID     IoAssignHardDiskLetters(PCWSTR SystemVolume);     /* the system's volume becomes C: */

/* RTL time (100 ns units since 1601, like NT) */
VOID RtlTimeToTimeFields(PLARGE_INTEGER Time, PTIME_FIELDS Fields);
BOOLEAN RtlTimeFieldsToTime(PTIME_FIELDS Fields, PLARGE_INTEGER Time);
VOID KeQuerySystemTime(PLARGE_INTEGER Time);

/* ================================================================ device interfaces */

/* ---- keyboard (ntddkbd.h) */
#define KEY_MAKE    0
#define KEY_BREAK   1
#define KEY_E0      2
#define KEY_E1      4
typedef struct _KEYBOARD_INPUT_DATA {
    USHORT UnitId;
    USHORT MakeCode;
    USHORT Flags;
    USHORT Reserved;
    ULONG  ExtraInformation;
} KEYBOARD_INPUT_DATA, *PKEYBOARD_INPUT_DATA;

/* ---- mouse (ntddmou.h) */
#define MOUSE_MOVE_RELATIVE         0
#define MOUSE_MOVE_ABSOLUTE         1
#define MOUSE_LEFT_BUTTON_DOWN      0x0001
#define MOUSE_LEFT_BUTTON_UP        0x0002
#define MOUSE_RIGHT_BUTTON_DOWN     0x0004
#define MOUSE_RIGHT_BUTTON_UP       0x0008
#define MOUSE_MIDDLE_BUTTON_DOWN    0x0010
#define MOUSE_MIDDLE_BUTTON_UP      0x0020
#define MOUSE_WHEEL                 0x0400
typedef struct _MOUSE_INPUT_DATA {
    USHORT UnitId;
    USHORT Flags;
    USHORT ButtonFlags;
    SHORT  ButtonData;
    ULONG  RawButtons;
    LONG   LastX;
    LONG   LastY;
    ULONG  ExtraInformation;
} MOUSE_INPUT_DATA, *PMOUSE_INPUT_DATA;

/* class service callback: port drivers hand records to the class driver (at DIRQL) */
typedef VOID (*PSERVICE_CALLBACK_ROUTINE)(PDEVICE_OBJECT ClassDevice, PVOID InputDataStart,
                                          PVOID InputDataEnd, PULONG InputDataConsumed);
typedef struct _CONNECT_DATA {
    PDEVICE_OBJECT ClassDeviceObject;
    PSERVICE_CALLBACK_ROUTINE ClassService;
} CONNECT_DATA, *PCONNECT_DATA;

#define IOCTL_INTERNAL_KEYBOARD_CONNECT CTL_CODE(FILE_DEVICE_KEYBOARD, 0x0080, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_INTERNAL_MOUSE_CONNECT    CTL_CODE(FILE_DEVICE_MOUSE, 0x0080, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_MOUSE_QUERY_ATTRIBUTES    CTL_CODE(FILE_DEVICE_MOUSE, 0, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _APX_MOUSE_ATTRIBUTES {
    ULONG Buttons;
    BOOLEAN HasWheel;
    BOOLEAN AbsoluteActive;     /* VirtualBox mouse integration currently in use */
    CHAR PortName[40];
} APX_MOUSE_ATTRIBUTES;

/* ---- video (ntddvdeo.h-ish) */
#define IOCTL_VIDEO_QUERY_FRAMEBUFFER   CTL_CODE(FILE_DEVICE_VIDEO, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_VIDEO_QUERY_MODES         CTL_CODE(FILE_DEVICE_VIDEO, 0x802, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_VIDEO_SET_MODE            CTL_CODE(FILE_DEVICE_VIDEO, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _VIDEO_MODE { USHORT Width, Height; } VIDEO_MODE;
typedef struct _VIDEO_MODE_LIST {
    ULONG Count;
    BOOLEAN CanChange;          /* the adapter can switch modes while running (Bochs/VirtualBox VBE interface) */
    ULONG VideoMemory;          /* bytes, 0 = unknown */
    VIDEO_MODE Modes[24];
    BOOLEAN AnySize;            /* any width and height up to the maximum (SVGA, VBE): window-sized modes */
    USHORT MaxWidth, MaxHeight;
    BOOLEAN AtStartup;          /* Milestone 35: the firmware's modes, which take effect at the next start (real PCs) */
    USHORT NativeWidth, NativeHeight;   /* the monitor's own, from its EDID; 0 unknown */
} VIDEO_MODE_LIST;
typedef struct _VIDEO_FRAMEBUFFER_INFO {
    PVOID FrameBuffer;          /* kernel virtual address of the linear framebuffer */
    PHYSICAL_ADDRESS PhysicalAddress;
    ULONG Width, Height, Pitch, BitsPerPixel;
    UCHAR RedPosition, GreenPosition, BluePosition, Reserved;
    ULONG VbeMode;
    CHAR AdapterName[48];
} VIDEO_FRAMEBUFFER_INFO, *PVIDEO_FRAMEBUFFER_INFO;

/* ---- the VMware SVGA II adapter (VirtualBox VMSVGA / VBoxSVGA; drivers/video/vmsvga.c) */
BOOLEAN  SvgaInitialize(PCI_DEVICE_INFO *Pci, ULONG Width, ULONG Height);
BOOLEAN  SvgaActive(VOID);
PCSTR    SvgaStatusText(VOID);                                  /* what the adapter is, or why SVGA is off */
VOID     SvgaSetStatusText(PCSTR Text);
NTSTATUS SvgaSetMode(ULONG Width, ULONG Height, PULONG Pitch);
ULONG    SvgaMaxWidth(VOID), SvgaMaxHeight(VOID), SvgaVramSize(VOID);
VOID     SvgaUpdate(LONG X, LONG Y, LONG W, LONG H);           /* tell the host what changed on screen */
VOID     SvgaPanicUpdate(VOID);
BOOLEAN  SvgaHasCursor(VOID);
VOID     SvgaDefineCursor(const ULONG *PremultipliedArgb, ULONG W, ULONG H, ULONG HotX, ULONG HotY);
VOID     SvgaMoveCursor(LONG X, LONG Y, BOOLEAN Visible);       /* X, Y: where the hot spot is */
BOOLEAN  SvgaHas3d(VOID);
PVOID    SvgaFifoReserve(ULONG Bytes);                          /* 3D: room for a command in the FIFO */
VOID     SvgaFifoCommit(ULONG Bytes);
VOID     SvgaSync(VOID);                                        /* wait until the host has done everything */
ULONG    SvgaFence(VOID);
VOID     SvgaWaitFence(ULONG Fence);
PUCHAR   SvgaVram(PULONG Size, PULONG ScreenBytes);
PUCHAR   SvgaFrameBuffer(VOID);                                 /* where the screen starts in it */
ULONG    SvgaPitch(VOID);
/* the desktop on the host's GPU (svga3d.c, experimental) */
BOOLEAN  Svga3dEnableDesktop(BOOLEAN Enable, ULONG Width, ULONG Height);   /* TRUE: on, after its self-test */
BOOLEAN  Svga3dDesktopActive(VOID);
PCSTR    Svga3dStatus(VOID);
VOID     Svga3dModeChanged(ULONG Width, ULONG Height);
VOID     Svga3dPresentFrame(LONG X, LONG Y, LONG W, LONG H);
BOOLEAN  Svga3dAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH);    /* the screen as shown is the background */
VOID     Svga3dAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha);

/* virtio-gpu (QEMU -device virtio-vga / virtio-vga-gl) */
BOOLEAN  VgpuInitialize(PCI_DEVICE_INFO *Pci, ULONG Width, ULONG Height);
BOOLEAN  VgpuActive(VOID);
BOOLEAN  VgpuHasVirgl(VOID);
PCSTR    VgpuStatusText(VOID);
PUCHAR   VgpuFrameBuffer(VOID);
ULONG    VgpuPitch(VOID);
ULONG    VgpuScreenResource(VOID);
VOID     VgpuGetDisplayHint(PULONG W, PULONG H, PULONG Gen);
VOID     VgpuUpdate(LONG X, LONG Y, LONG W, LONG H);
NTSTATUS VgpuSetMode(ULONG Width, ULONG Height);
BOOLEAN  VgpuHasCursor(VOID);
VOID     VgpuDefineCursor(const ULONG *PremultipliedArgb, ULONG W, ULONG H, ULONG HotX, ULONG HotY);
VOID     VgpuMoveCursor(LONG X, LONG Y, BOOLEAN Visible);
PVOID    VgpuBeginCommand(ULONG ReqLen, PULONG Slot);
ULONG    VgpuEndCommand(ULONG Slot, ULONG ReqLen, BOOLEAN Wait, PVOID Resp, ULONG RespLen);
ULONG    VgpuMaxRequest(VOID);
VOID     VgpuFlushQueue(VOID);
VOID     VgpuPanicUpdate(VOID);
ULONG    VgpuMaxWidth(VOID), VgpuMaxHeight(VOID);
/* VirGL 3D desktop on virtio-gpu (experimental) */
BOOLEAN  VirglEnableDesktop(BOOLEAN Enable, ULONG Width, ULONG Height);
BOOLEAN  VirglDesktopActive(VOID);
PCSTR    VirglStatus(VOID);
VOID     VirglModeChanged(ULONG Width, ULONG Height);
VOID     VirglPresentFrame(LONG X, LONG Y, LONG W, LONG H);
BOOLEAN  VirglAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH);
VOID     VirglAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha);
/* the display, whichever adapter (SVGA II or virtio-gpu) drives it */
VOID     VidStartGuestDisplay(VOID);         /* VirtualBox's display driver, when Apex Guest Additions are installed */
PCSTR    VidStatusText(VOID);
VOID     VidUpdate(LONG X, LONG Y, LONG W, LONG H);
VOID     VidPanicUpdate(VOID);
BOOLEAN  VidHasCursor(VOID);
VOID     VidDefineCursor(const ULONG *PremultipliedArgb, ULONG W, ULONG H, ULONG HotX, ULONG HotY);
VOID     VidMoveCursor(LONG X, LONG Y, BOOLEAN Visible);
VOID     VidGetDisplayHint(PULONG Width, PULONG Height, PULONG Generation);
PCSTR    VidHostName(VOID);                                     /* "QEMU" or "VirtualBox" */
BOOLEAN  Vid3dEnableDesktop(BOOLEAN Enable, ULONG Width, ULONG Height);
BOOLEAN  Vid3dDesktopActive(VOID);
PCSTR    Vid3dStatus(VOID);
BOOLEAN  Vid3dAnimBegin(const ULONG *Img, ULONG ImgW, ULONG ImgH);
VOID     Vid3dAnimFrame(LONG RX, LONG RY, LONG RW, LONG RH, LONG DX0, LONG DY0, LONG DX1, LONG DY1, ULONG Alpha);
/* VirtualBox's display hints (auto-resize): 0 x 0 when there's no new one */
VOID     VBoxGetDisplayHint(PULONG Width, PULONG Height, PULONG Generation);

/* ---- audio */
#define IOCTL_AUD_PLAY_WAVE         CTL_CODE(FILE_DEVICE_SOUND, 0x801, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_AUD_STOP_ALL          CTL_CODE(FILE_DEVICE_SOUND, 0x802, METHOD_NEITHER, FILE_ANY_ACCESS)
#define IOCTL_AUD_QUERY_INFO        CTL_CODE(FILE_DEVICE_SOUND, 0x803, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AUD_SET_VOLUME        CTL_CODE(FILE_DEVICE_SOUND, 0x804, METHOD_BUFFERED, FILE_ANY_ACCESS)

typedef struct _AUD_PLAY_REQUEST {
    PVOID WaveFile;             /* RIFF/WAVE image in memory (must stay valid while playing) */
    ULONG WaveFileSize;
    ULONG Volume;               /* 0..256 */
} AUD_PLAY_REQUEST;

/* the media stream: one long-playing voice (Media Player) that sounds can't steal,
   with pause, seek and a tap for visualizers */
#define IOCTL_AUD_STREAM_START      CTL_CODE(FILE_DEVICE_SOUND, 0x810, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AUD_STREAM_CONTROL    CTL_CODE(FILE_DEVICE_SOUND, 0x811, METHOD_BUFFERED, FILE_ANY_ACCESS)
#define IOCTL_AUD_STREAM_QUERY      CTL_CODE(FILE_DEVICE_SOUND, 0x812, METHOD_BUFFERED, FILE_ANY_ACCESS)
enum { AUD_STREAM_STOP, AUD_STREAM_PAUSE, AUD_STREAM_RESUME, AUD_STREAM_SEEK, AUD_STREAM_VOLUME };
typedef struct _AUD_STREAM_START {
    PVOID WaveFile;             /* must stay valid until stopped */
    ULONG WaveFileSize;
    ULONG Volume;               /* 0..256 */
    ULONG StartFrame;
} AUD_STREAM_START;
typedef struct _AUD_STREAM_CONTROL { ULONG Op, Value; } AUD_STREAM_CONTROL;
#define AUD_TAP 256
typedef struct _AUD_STREAM_STATUS {
    BOOLEAN Active, Paused;
    ULONG Position, Frames, Rate;          /* in the file's frames */
    SHORT Tap[AUD_TAP];                    /* the latest mono output of the stream */
} AUD_STREAM_STATUS;

typedef struct _AUD_DEVICE_INFO {
    BOOLEAN Present;
    CHAR HardwareName[48];
    ULONG SampleRate;
    ULONG Channels;
    ULONG MasterVolume;         /* 0..256 */
    ULONG ActiveVoices;
    ULONG BuffersPlayed;
} AUD_DEVICE_INFO;

/* miniport -> class interface (like portcls for WaveCyclic miniports) */
typedef struct _AUD_MINIPORT {
    CHAR Name[48];
    ULONG SampleRate;
} AUD_MINIPORT;
NTSTATUS AudRegisterMiniport(AUD_MINIPORT *Miniport);
VOID     AudMixerRender(PSHORT Stereo, ULONG Frames);   /* called by miniports at <= DISPATCH */
BOOLEAN  AudIsMiniportRegistered(VOID);

VOID     VBoxSetMouseRelative(BOOLEAN Relative);              /* drivers/input/vboxguest.c */
/* HGCM: calls to VirtualBox's host services (shared clipboard, shared folders, drag and drop) */
typedef enum { VBOX_ARG_U32 = 1, VBOX_ARG_U64, VBOX_ARG_BUFFER } VBOX_ARG_TYPE;
typedef struct {
    VBOX_ARG_TYPE Type;
    ULONGLONG Value;            /* U32 / U64, in and out */
    PVOID Buffer;               /* BUFFER: kernel memory */
    ULONG Size;                 /* BUFFER: its size in; what the host says out */
    ULONG Direction;            /* BUFFER: 1 to the host, 2 from it, 0/3 both */
} VBOX_HGCM_ARG;
#define VBOX_U32(v)         { VBOX_ARG_U32, (v), NULL, 0, 0 }
#define VBOX_U64(v)         { VBOX_ARG_U64, (v), NULL, 0, 0 }
#define VBOX_BUF(p, n, d)   { VBOX_ARG_BUFFER, 0, (p), (n), (d) }
BOOLEAN  VBoxHgcmAvailable(VOID);
NTSTATUS VBoxHgcmConnect(PCSTR Service, PULONG ClientId);
VOID     VBoxHgcmDisconnect(ULONG ClientId);
LONG     VBoxHgcmCall(ULONG ClientId, ULONG Function, VBOX_HGCM_ARG *Args, ULONG Count, ULONG TimeoutMs);  /* IPRT rc */

/* streams for programs (games, emulators): 16-bit PCM at any rate, mixed with everything else */
LONG     AudStreamOpen(ULONG Rate, ULONG Channels);          /* a stream number, or -1 */
ULONG    AudStreamWrite(LONG Stream, const SHORT *Data, ULONG Frames, ULONG Channels, BOOLEAN NoWait);
ULONG    AudStreamQueued(LONG Stream);                        /* frames not played yet */
ULONG    AudStreamOutputRate(VOID);                                 /* the hardware's rate, 0 = no sound card */
VOID     AudStreamSetVolume(LONG Stream, ULONG Volume);       /* 0..256 */
VOID     AudStreamClose(LONG Stream);
VOID     AudStreamInitialize(VOID);
/* game controllers (Milestone 38, drivers/usb/usbhid.c): USB HID joysticks and gamepads, and Xbox 360-style
   (XInput) pads. Axes are -32768..32767 (X, Y, Z, Rx, Ry, Rz, then sliders), the D-pad/hat a POV in
   hundredths of a degree (-1 centred); XInput pads also give their own layout (JoyGetXInput). */
#define JOY_MAX 8
#define JOY_AXES 8
typedef struct _JOY_INFO { CHAR Name[64]; USHORT Vid, Pid; UCHAR Axes, Buttons, Pov, XInput; ULONG AxisMask; } JOY_INFO, *PJOY_INFO;
typedef struct _JOY_STATE { LONG Axis[JOY_AXES]; ULONG Buttons; LONG Pov; ULONG Packet; } JOY_STATE, *PJOY_STATE;
typedef struct _JOY_XINPUT { USHORT Buttons; UCHAR LeftTrigger, RightTrigger; SHORT LX, LY, RX, RY; ULONG Packet; } JOY_XINPUT, *PJOY_XINPUT;
ULONG   JoyCount(VOID);                                  /* the slots in use are 0..JoyCount()-1, gaps allowed */
BOOLEAN JoyGetInfo(ULONG Index, PJOY_INFO Info);         /* FALSE: nothing in that slot */
BOOLEAN JoyGetState(ULONG Index, PJOY_STATE State);
BOOLEAN JoyGetXInput(ULONG Index, PJOY_XINPUT State);    /* any pad, in XInput's layout */


/* speech (Milestone 38, apexwin/narrator/narrator.c): ApexOS's voices, for Narrator and for Windows
   programs (SAPI 5 and SAPI 4). Rate is SAPI's: -10 (a third of normal speed) .. 10 (three times). */
typedef struct _SPK_VOICE_INFO {
    CHAR Name[48], Gender[8], Age[8], Language[8], Vendor[32], Id[16];
} SPK_VOICE_INFO, *PSPK_VOICE_INFO;
enum { SPK_QUEUED = 1, SPK_SPEAKING = 2, SPK_DONE = 3 };
ULONG    SpkVoiceCount(VOID);
BOOLEAN  SpkVoiceInfo(ULONG Voice, PSPK_VOICE_INFO Out);
ULONG    SpkDefaultVoice(VOID);
LONG     SpkDefaultRate(VOID);
VOID     SpkSetDefaults(ULONG Voice, LONG Rate);
ULONG    SpkNewOwner(VOID);
ULONG    SpkSpeak(ULONG Owner, ULONG Voice, LONG Rate, ULONG Volume, PCSTR Text);   /* a job number, 0 = not queued */
ULONG    SpkSpeakEx(ULONG Owner, ULONG Voice, LONG Rate, ULONG Volume, int Pitch, PCSTR Text);
ULONG    SpkState(ULONG Job);
VOID     SpkPurge(ULONG Owner);
VOID     SpkPause(ULONG Owner, BOOLEAN Pause);
ULONG    SpkRender(ULONG Voice, LONG Rate, PCSTR Text, PSHORT Out, ULONG Max, PULONG SampleRate);   /* Out NULL: just the count */

/* the crash record (drivers/storage/atapi.c, Milestone 27): 16 sectors in front of disk 0's first partition */
NTSTATUS IoWriteCrashRecord(const CRASH_RECORD *Record);   /* at the stop: polled I/O, interrupts off */
NTSTATUS IoReadCrashRecord(CRASH_RECORD *Record);          /* STATUS_NOT_FOUND when there's none */
NTSTATUS IoClearCrashRecord(VOID);

/* ------------------------------------------------------------ volume control (Milestone 38) */
#define FSCTL_APEX_CHECK_VOLUME   0x00094001     /* FAT: CHKDSK; in/out IO_CHECK_RESULT */
#define FSCTL_APEX_IS_DIRTY       0x00094002     /* out BOOLEAN: the volume wasn't marked clean (not shut down properly) */
#define FSCTL_APEX_MARK_CLEAN     0x00094003     /* at shutdown */
typedef struct _IO_CHECK_RESULT {
    BOOLEAN Fix;                    /* in: repair what's found (CHKDSK /F) */
    BOOLEAN FatsDiffer;             /* the two copies of the FAT didn't agree */
    BOOLEAN Fixed;                  /* corrections were written */
    ULONG Files, Folders;
    ULONG BadEntries;               /* directory entries that pointed at clusters that aren't there */
    ULONG CrossLinked;              /* files that shared clusters with another */
    ULONG BadSizes;                 /* file sizes that didn't match the data */
    ULONG LostChains, LostKb;
    ULONG TotalKb, FreeKb, ClusterBytes;
    volatile ULONG *Permille;       /* in: where to report progress (0 - 1000), may be NULL */
} IO_CHECK_RESULT;
NTSTATUS ZwFsControlFile(HANDLE File, ULONG Code, PVOID In, ULONG InLength, PVOID Out, ULONG OutLength);
NTSTATUS IoCheckVolume(WCHAR Letter, IO_CHECK_RESULT *Result);    /* STATUS_INVALID_DEVICE_REQUEST: not FAT */
BOOLEAN  IoVolumeWasDirty(WCHAR Letter);
VOID     IoShutdownSystem(VOID);
VOID     NvmeShutdown(VOID);                                       /* drivers/storage/nvme.c (Milestone 37) */                                   /* every volume marked clean, NVMe drives told */
#define  IO_CHKDSK_FLAG  L"C:\\ApexOS\\CHKDSK.FLG"                     /* CHKDSK /F on C: at the next start */

#endif
