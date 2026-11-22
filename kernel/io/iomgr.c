/*
 * iomgr.c - I/O Manager: driver/device objects, IRPs, boot driver startup
 */
#include "../inc/apex.h"

POBJECT_TYPE IoDriverObjectType;
POBJECT_TYPE IoDeviceObjectType;

/* boot drivers linked into the kernel image, started in this order */
extern NTSTATUS ApxVidDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS PciDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS KbdClassDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS MouClassDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS I8042DriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS VBoxGuestDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS ApxAudDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS HdaDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS Ac97DriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS Sb16DriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS NullDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS CdfsDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS FatDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS ExfatDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS NtfsDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS Ext4DriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS AtapiDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS FloppyDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS UsbDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS TcpipDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern NTSTATUS AcpiDriverEntry(PDRIVER_OBJECT, PUNICODE_STRING);
extern VOID IopInitializeFileSystemSupport(VOID);

static const struct {
    PCWSTR Name;
    PDRIVER_INITIALIZE Entry;
    PCSTR Description;
    PCSTR Status;
    PCSTR DisableSwitch;        /* boot option that skips this driver */
} IopBootDrivers[] = {
    { L"\\Driver\\Null",      NullDriverEntry,      "Null device",                    "Starting system devices...", NULL },
    { L"\\Driver\\ApxVid",    ApxVidDriverEntry,    "Standard VGA display (VESA)", "Starting display...", NULL },
    { L"\\Driver\\Pci",       PciDriverEntry,       "PCI bus driver",                 "Scanning the PCI bus...", NULL },
    { L"\\Driver\\ACPI",      AcpiDriverEntry,      "ACPI (ACPICA): power, battery, lid and thermal", "Starting power management...", "/NOACPI" },
    { L"\\Driver\\Kbdclass",  KbdClassDriverEntry,  "Keyboard class driver",          "Starting input devices...", NULL },
    { L"\\Driver\\Mouclass",  MouClassDriverEntry,  "Mouse class driver",             NULL, NULL },
    { L"\\Driver\\i8042prt",  I8042DriverEntry,     "i8042 keyboard and PS/2 mouse",  NULL, NULL },
    { L"\\Driver\\GuestIntegration", VBoxGuestDriverEntry, "Mouse integration",   NULL, "/NOMOUSEINTEGRATION" },
    { L"\\Driver\\ApxAudio",  ApxAudDriverEntry,    "ApexOS audio mixer",             "Starting audio...", "/NOSOUND" },
    { L"\\Driver\\Hda",       HdaDriverEntry,       "Intel High Definition Audio",    NULL, "/NOSOUND" },
    { L"\\Driver\\Ac97",      Ac97DriverEntry,      "Intel ICH AC'97 audio",          NULL, "/NOSOUND" },
    { L"\\Driver\\Sb16",      Sb16DriverEntry,      "Creative Sound Blaster 16",      NULL, "/NOSOUND" },
    { L"\\FileSystem\\Cdfs",  CdfsDriverEntry,      "CD-ROM file system",             "Loading file systems...", "/NODISK" },
    { L"\\FileSystem\\Fastfat", FatDriverEntry,     "FAT file system",                NULL, "/NODISK" },
    { L"\\FileSystem\\Exfat", ExfatDriverEntry,     "exFAT file system",              NULL, "/NODISK" },
    { L"\\FileSystem\\Ntfs",  NtfsDriverEntry,      "NTFS file system",               NULL, "/NODISK" },
    { L"\\FileSystem\\Ext4",  Ext4DriverEntry,      "ext4 file system",               NULL, "/NODISK" },
    { L"\\Driver\\atapi",     AtapiDriverEntry,     "IDE and SATA (AHCI) disks and CD drives",    "Starting disk drives...", "/NODISK" },
    { L"\\Driver\\Flpydisk",  FloppyDriverEntry,    "Floppy disk drives",             NULL, "/NODISK" },
    { L"\\Driver\\Usbstor",   UsbDriverEntry,       "USB controllers and USB drives", NULL, "/NOUSB" },
    { L"\\Driver\\Tcpip",     TcpipDriverEntry,     "Network adapters and TCP/IP",     "Starting networking...", "/NONET" },
};

NTSTATUS IoCreateDriver(PCWSTR DriverName, PDRIVER_INITIALIZE InitRoutine, PCSTR Description)
{
    PDRIVER_OBJECT drv;
    NTSTATUS st = ObCreateObject(IoDriverObjectType, DriverName, sizeof(DRIVER_OBJECT), (PVOID *)&drv);
    if (!NT_SUCCESS(st)) return st;
    drv->Type = 4;
    drv->Size = sizeof(DRIVER_OBJECT);
    drv->DriverInit = InitRoutine;
    drv->DriverName = *ObGetObjectName(drv);
    if (Description) strncpy(drv->Description, Description, sizeof(drv->Description) - 1);
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        drv->MajorFunction[i] = NULL;
    UNICODE_STRING reg;
    RtlInitUnicodeString(&reg, L"\\Registry\\Machine\\System\\CurrentControlSet\\Services");
    st = InitRoutine(drv, &reg);
    if (!NT_SUCCESS(st))
        DbgPrint("Io: %S failed to start (status %08x)\n", DriverName, st);
    return st;
}

/* how each boot driver started, for System Information */
static NTSTATUS IopDriverStatus[ARRAYSIZE(IopBootDrivers)];
static UCHAR IopDriverState[ARRAYSIZE(IopBootDrivers)];      /* 0 not yet, 1 started, 2 failed, 3 skipped */

ULONG IoQueryBootDrivers(IO_DRIVER_INFO *Out, ULONG Max)
{
    ULONG n = 0;
    for (ULONG i = 0; i < ARRAYSIZE(IopBootDrivers) && n < Max; i++, n++) {
        IO_DRIVER_INFO *o = &Out[n];
        memset(o, 0, sizeof(*o));
        _snprintf(o->Name, sizeof(o->Name), "%S", IopBootDrivers[i].Name);
        strncpy(o->Description, IopBootDrivers[i].Description, sizeof(o->Description) - 1);
        o->State = IopDriverState[i];
        o->Status = IopDriverStatus[i];
        if (IopBootDrivers[i].DisableSwitch) strncpy(o->Switch, IopBootDrivers[i].DisableSwitch, sizeof(o->Switch) - 1);
    }
    return n;
}

VOID IoInitSystem(VOID (*Progress)(PCSTR Text))
{
    ObCreateObjectType(L"Driver", NULL, &IoDriverObjectType);
    ObCreateObjectType(L"Device", NULL, &IoDeviceObjectType);
    ObCreateDirectory(L"\\FileSystem", NULL);
    IopInitializeFileSystemSupport();
    for (ULONG i = 0; i < ARRAYSIZE(IopBootDrivers); i++) {
        if (IopBootDrivers[i].DisableSwitch && KeHasBootOption(IopBootDrivers[i].DisableSwitch)) {
            DbgPrint("Io: %S skipped (%s)\n", IopBootDrivers[i].Name, IopBootDrivers[i].DisableSwitch);
            IopDriverState[i] = 3;
            continue;
        }
        if (Progress && IopBootDrivers[i].Status)
            Progress(IopBootDrivers[i].Status);
        IopDriverStatus[i] = IoCreateDriver(IopBootDrivers[i].Name, IopBootDrivers[i].Entry, IopBootDrivers[i].Description);
        IopDriverState[i] = NT_SUCCESS(IopDriverStatus[i]) ? 1 : 2;
    }

    /* \SystemRoot: the folder that holds the running system - C:\ApexOS on an
       installed system, \APEX on the disc. Look where we booted from first. */
    static const PCSTR places[2][2] = {
        { "\\Device\\CdRom%u", "\\APEX" },
        { "\\Device\\HarddiskVolume%u", "\\ApexOS" },
    };
    int first = KeHasBootOption("/BOOTMEDIA=HDD") ? 1 : 0;
    BOOLEAN found = FALSE;
    WCHAR sysvol[48] = L"";
    /* on the hard disk, the active partition of disk 0 first (Setup marks the one it installed to) */
    ULONG activeVol = 0;
    DISK_LAYOUT *lay = ExAllocatePoolWithTag(NonPagedPool, sizeof(DISK_LAYOUT), 'loIo');
    if (lay && NT_SUCCESS(IoQueryDiskLayout(0, lay)))
        for (ULONG i = 0; i < lay->Count; i++)
            if (lay->Partitions[i].Active && lay->Partitions[i].DeviceName[0]) {
                PCWSTR n = lay->Partitions[i].DeviceName + 22;      /* after \Device\HarddiskVolume */
                while (*n >= '0' && *n <= '9') activeVol = activeVol * 10 + (*n++ - '0');
            }
    if (lay) ExFreePool(lay);
    for (int k = 0; k < 2 && !found; k++) {
        int p = k ? 1 - first : first;
        for (ULONG j = p ? 0 : 0; j < (p ? 33u : 4u) && !found; j++) {
            ULONG i = j;
            if (p) {                                     /* 0 = the active one, then 1..32 */
                if (j == 0) { if (!activeVol) continue; i = activeVol; }
                else if (j == activeVol) continue;
            }
            WCHAR probe[80], root[60];
            CHAR a[80], dev[40];
            _snprintf(dev, sizeof(dev), places[p][0], i);
            _snprintf(a, sizeof(a), "%s%s\\SYSTEM32\\APEXKRNL.EXE", dev, places[p][1]);
            RtlAnsiToUnicode(probe, ARRAYSIZE(probe), a);
            HANDLE h;
            if (NT_SUCCESS(ZwOpenFile(&h, probe, FILE_NON_DIRECTORY_FILE))) {
                ZwClose(h);
                _snprintf(a, sizeof(a), "%s%s", dev, places[p][1]);
                RtlAnsiToUnicode(root, ARRAYSIZE(root), a);
                ObCreateSymbolicLink(L"\\SystemRoot", root);
                DbgPrint("Io: \\SystemRoot -> %S\n", root);
                if (p) RtlAnsiToUnicode(sysvol, ARRAYSIZE(sysvol), dev);
                found = TRUE;
            }
        }
    }
    if (!KeHasBootOption("/NODISK")) IoAssignHardDiskLetters(sysvol[0] ? sysvol : NULL);
    KeLoadKernelSymbols(L"\\SystemRoot\\SYSTEM32\\APEXKRNL.SYM");   /* names on the stop screen (Milestone 35) */
    VidStartGuestDisplay();                              /* VirtualBox's display driver, with Guest Additions */
    DbgPrint("Io: boot drivers started\n");
}

NTSTATUS IoCreateDevice(PDRIVER_OBJECT DriverObject, ULONG DeviceExtensionSize, PCWSTR DeviceName,
                        ULONG DeviceType, ULONG Characteristics, BOOLEAN Exclusive,
                        PDEVICE_OBJECT *DeviceObject)
{
    UNREFERENCED_PARAMETER(Exclusive);
    PDEVICE_OBJECT dev;
    ULONG size = ALIGN_UP(sizeof(DEVICE_OBJECT), 8) + DeviceExtensionSize;
    NTSTATUS st = ObCreateObject(IoDeviceObjectType, DeviceName, size, (PVOID *)&dev);
    if (!NT_SUCCESS(st)) return st;
    memset(dev, 0, size);
    dev->Type = 3;
    dev->Size = (USHORT)size;
    dev->DriverObject = DriverObject;
    dev->DeviceType = DeviceType;
    dev->Characteristics = Characteristics;
    dev->StackSize = 1;
    dev->DeviceExtension = DeviceExtensionSize ? (PUCHAR)dev + ALIGN_UP(sizeof(DEVICE_OBJECT), 8) : NULL;
    dev->NextDevice = DriverObject->DeviceObject;
    DriverObject->DeviceObject = dev;
    *DeviceObject = dev;
    return STATUS_SUCCESS;
}

VOID IoDeleteDevice(PDEVICE_OBJECT DeviceObject)
{
    PDEVICE_OBJECT *pp = &DeviceObject->DriverObject->DeviceObject;
    while (*pp && *pp != DeviceObject) pp = &(*pp)->NextDevice;
    if (*pp) *pp = DeviceObject->NextDevice;
    ObDereferenceObject(DeviceObject);
}

NTSTATUS IoGetDeviceObjectPointer(PCWSTR Name, PDEVICE_OBJECT *DeviceObject)
{
    return ObReferenceObjectByName(Name, IoDeviceObjectType, (PVOID *)DeviceObject);
}

/* ------------------------------------------------------------ IRPs */
PIRP IoAllocateIrp(CCHAR StackSize)
{
    if (StackSize > IRP_MAX_STACK) StackSize = IRP_MAX_STACK;
    PIRP irp = ExAllocatePoolZero(NonPagedPool, sizeof(IRP), ' prI');
    if (!irp) return NULL;
    irp->Type = 6;
    irp->Size = sizeof(IRP);
    irp->StackCount = StackSize;
    irp->CurrentLocation = StackSize;          /* IoCallDriver pre-decrements */
    InitializeListHead(&irp->ListEntry);
    return irp;
}

VOID IoFreeIrp(PIRP Irp) { ExFreePool(Irp); }

NTSTATUS IoCallDriver(PDEVICE_OBJECT DeviceObject, PIRP Irp)
{
    Irp->CurrentLocation--;
    if (Irp->CurrentLocation < 0)
        KeBugCheckEx(0x35 /* NO_MORE_IRP_STACK_LOCATIONS */, (ULONG_PTR)Irp, 0, 0, 0);
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    sp->DeviceObject = DeviceObject;
    if (!DeviceObject || !DeviceObject->DriverObject) {          /* a caller bug: fail the request instead of crashing */
        DbgPrint("IoCallDriver: no device (called from %p)\n", __builtin_return_address(0));
        Irp->IoStatus.Status = STATUS_NO_SUCH_DEVICE;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_NO_SUCH_DEVICE;
    }
    PDRIVER_DISPATCH d = DeviceObject->DriverObject->MajorFunction[sp->MajorFunction];
    if (!d) {
        Irp->IoStatus.Status = STATUS_INVALID_DEVICE_REQUEST;
        Irp->IoStatus.Information = 0;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_INVALID_DEVICE_REQUEST;
    }
    return d(DeviceObject, Irp);
}

VOID IoCompleteRequest(PIRP Irp, CCHAR PriorityBoost)
{
    if (Irp->UserIosb)
        *Irp->UserIosb = Irp->IoStatus;
    if (Irp->UserEvent)
        KeSetEvent(Irp->UserEvent, PriorityBoost, FALSE);
}

static PIRP IopBuildIrp(UCHAR Major, PDEVICE_OBJECT Dev, PKEVENT Event, PIO_STATUS_BLOCK Iosb)
{
    PIRP irp = IoAllocateIrp(Dev->StackSize ? Dev->StackSize : 1);
    if (!irp) return NULL;
    irp->UserEvent = Event;
    irp->UserIosb = Iosb;
    PIO_STACK_LOCATION sp = IoGetNextIrpStackLocation(irp);
    sp->MajorFunction = Major;
    return irp;
}

PIRP IoBuildDeviceIoControlRequest(ULONG IoControlCode, PDEVICE_OBJECT DeviceObject,
                                   PVOID InputBuffer, ULONG InputBufferLength,
                                   PVOID OutputBuffer, ULONG OutputBufferLength,
                                   BOOLEAN InternalDeviceIoControl, PKEVENT Event,
                                   PIO_STATUS_BLOCK IoStatusBlock)
{
    PIRP irp = IopBuildIrp(InternalDeviceIoControl ? IRP_MJ_INTERNAL_DEVICE_CONTROL : IRP_MJ_DEVICE_CONTROL,
                           DeviceObject, Event, IoStatusBlock);
    if (!irp) return NULL;
    PIO_STACK_LOCATION sp = IoGetNextIrpStackLocation(irp);
    sp->Parameters.DeviceIoControl.IoControlCode = IoControlCode;
    sp->Parameters.DeviceIoControl.InputBufferLength = InputBufferLength;
    sp->Parameters.DeviceIoControl.OutputBufferLength = OutputBufferLength;
    sp->Parameters.DeviceIoControl.Type3InputBuffer = InputBuffer;
    irp->SystemBuffer = InputBuffer;
    irp->UserBuffer = OutputBuffer;
    return irp;
}

PIRP IoBuildSynchronousFsdRequest(ULONG MajorFunction, PDEVICE_OBJECT DeviceObject,
                                  PVOID Buffer, ULONG Length, PLARGE_INTEGER StartingOffset,
                                  PKEVENT Event, PIO_STATUS_BLOCK IoStatusBlock)
{
    PIRP irp = IopBuildIrp((UCHAR)MajorFunction, DeviceObject, Event, IoStatusBlock);
    if (!irp) return NULL;
    PIO_STACK_LOCATION sp = IoGetNextIrpStackLocation(irp);
    sp->Parameters.Read.Length = Length;
    if (StartingOffset) sp->Parameters.Read.ByteOffset = *StartingOffset;
    irp->SystemBuffer = Buffer;
    irp->UserBuffer = Buffer;
    return irp;
}

NTSTATUS IoSyncDeviceControl(PDEVICE_OBJECT DeviceObject, ULONG IoControlCode,
                             PVOID InputBuffer, ULONG InputLength,
                             PVOID OutputBuffer, ULONG OutputLength, PULONG_PTR Information)
{
    KEVENT ev;
    IO_STATUS_BLOCK iosb = { 0, 0 };
    KeInitializeEvent(&ev, NotificationEvent, FALSE);
    PIRP irp = IoBuildDeviceIoControlRequest(IoControlCode, DeviceObject, InputBuffer, InputLength,
                                             OutputBuffer, OutputLength, FALSE, &ev, &iosb);
    if (!irp) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = IoCallDriver(DeviceObject, irp);
    if (st == STATUS_PENDING) {
        KeWaitForSingleObject(&ev, Executive, KernelMode, FALSE, NULL);
        st = iosb.Status;
    } else {
        st = irp->IoStatus.Status;
    }
    if (Information) *Information = irp->IoStatus.Information;
    IoFreeIrp(irp);
    return st;
}

/* ------------------------------------------------------------ \Device\Null */
static NTSTATUS NullDispatch(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    Irp->IoStatus.Information = 0;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

NTSTATUS NullDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(Drv, 0, L"\\Device\\Null", FILE_DEVICE_NULL, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    strcpy(dev->Description, "Null device");
    for (int i = 0; i <= IRP_MJ_MAXIMUM_FUNCTION; i++)
        Drv->MajorFunction[i] = NullDispatch;
    return STATUS_SUCCESS;
}
