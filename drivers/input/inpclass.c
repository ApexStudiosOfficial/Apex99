/*
 * inpclass.c - keyboard and mouse class drivers (kbdclass / mouclass)
 *
 * Port drivers (i8042prt, VBoxGuest) push KEYBOARD_INPUT_DATA /
 * MOUSE_INPUT_DATA records into the class device through its service
 * callback. Readers (the window manager's raw input thread) send
 * IRP_MJ_READ; reads complete immediately when data is queued or stay
 * pending until the next record arrives.
 */
#include "inpclass.h"

typedef struct _CLASS_EXTENSION {
    BOOLEAN IsMouse;
    ULONG RecordSize;
    ULONG Capacity;
    PUCHAR Ring;
    ULONG Head, Count;
    LIST_ENTRY PendingIrps;
    KDPC CompletionDpc;
    APX_MOUSE_ATTRIBUTES MouseAttributes;
    ULONG Dropped;
} CLASS_EXTENSION, *PCLASS_EXTENSION;

/* copy up to Max records out of the ring; interrupts must be disabled */
static ULONG ClasspDequeue(PCLASS_EXTENSION ext, PUCHAR Out, ULONG Max)
{
    ULONG n = MIN(Max, ext->Count);
    for (ULONG i = 0; i < n; i++) {
        memcpy(Out + i * ext->RecordSize, ext->Ring + ext->Head * ext->RecordSize, ext->RecordSize);
        ext->Head = (ext->Head + 1) % ext->Capacity;
    }
    ext->Count -= n;
    return n;
}

static VOID ClasspCompletionDpc(PKDPC Dpc, PVOID Context, PVOID A1, PVOID A2)
{
    UNREFERENCED_PARAMETER(Dpc); UNREFERENCED_PARAMETER(A1); UNREFERENCED_PARAMETER(A2);
    PCLASS_EXTENSION ext = Context;
    for (;;) {
        ULONG f = KiDisableInterrupts();
        if (ext->Count == 0 || IsListEmpty(&ext->PendingIrps)) {
            KiRestoreInterrupts(f);
            return;
        }
        PIRP irp = CONTAINING_RECORD(RemoveHeadList(&ext->PendingIrps), IRP, ListEntry);
        PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(irp);
        ULONG got = ClasspDequeue(ext, irp->SystemBuffer, sp->Parameters.Read.Length / ext->RecordSize);
        KiRestoreInterrupts(f);
        irp->IoStatus.Status = STATUS_SUCCESS;
        irp->IoStatus.Information = got * ext->RecordSize;
        IoCompleteRequest(irp, ext->IsMouse ? IO_MOUSE_INCREMENT : IO_KEYBOARD_INCREMENT);
    }
}

/* Service callback: called by port drivers, usually from their ISR. */
static VOID ClasspServiceCallback(PDEVICE_OBJECT ClassDevice, PVOID Start, PVOID End, PULONG Consumed)
{
    PCLASS_EXTENSION ext = ClassDevice->DeviceExtension;
    ULONG f = KiDisableInterrupts();
    ULONG count = 0;
    for (PUCHAR p = Start; p < (PUCHAR)End; p += ext->RecordSize, count++) {
        if (ext->IsMouse && ext->Count) {
            /* coalesce consecutive absolute positions (relative packets stay separate so
               pointer acceleration sees each one) */
            PMOUSE_INPUT_DATA in = (PMOUSE_INPUT_DATA)p;
            ULONG lastIdx = (ext->Head + ext->Count - 1) % ext->Capacity;
            PMOUSE_INPUT_DATA last = (PMOUSE_INPUT_DATA)(ext->Ring + lastIdx * ext->RecordSize);
            if (in->ButtonFlags == 0 && last->ButtonFlags == 0 &&
                (in->Flags & MOUSE_MOVE_ABSOLUTE) && (last->Flags & MOUSE_MOVE_ABSOLUTE)) {
                last->LastX = in->LastX;
                last->LastY = in->LastY;
                continue;
            }
        }
        if (ext->Count == ext->Capacity) {           /* full: drop the oldest */
            ext->Head = (ext->Head + 1) % ext->Capacity;
            ext->Count--;
            ext->Dropped++;
        }
        ULONG tail = (ext->Head + ext->Count) % ext->Capacity;
        memcpy(ext->Ring + tail * ext->RecordSize, p, ext->RecordSize);
        ext->Count++;
    }
    KiRestoreInterrupts(f);
    if (Consumed) *Consumed = count;
    KeInsertQueueDpc(&ext->CompletionDpc, NULL, NULL);
}

static NTSTATUS ClasspRead(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PCLASS_EXTENSION ext = Dev->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    ULONG max = sp->Parameters.Read.Length / ext->RecordSize;
    if (max == 0) {
        Irp->IoStatus.Status = STATUS_BUFFER_TOO_SMALL;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_BUFFER_TOO_SMALL;
    }
    ULONG f = KiDisableInterrupts();
    if (ext->Count) {
        ULONG got = ClasspDequeue(ext, Irp->SystemBuffer, max);
        KiRestoreInterrupts(f);
        Irp->IoStatus.Status = STATUS_SUCCESS;
        Irp->IoStatus.Information = got * ext->RecordSize;
        IoCompleteRequest(Irp, IO_NO_INCREMENT);
        return STATUS_SUCCESS;
    }
    IoMarkIrpPending(Irp);
    InsertTailList(&ext->PendingIrps, &Irp->ListEntry);
    KiRestoreInterrupts(f);
    return STATUS_PENDING;
}

static NTSTATUS ClasspDeviceControl(PDEVICE_OBJECT Dev, PIRP Irp)
{
    PCLASS_EXTENSION ext = Dev->DeviceExtension;
    PIO_STACK_LOCATION sp = IoGetCurrentIrpStackLocation(Irp);
    NTSTATUS st = STATUS_SUCCESS;
    ULONG_PTR info = 0;
    switch (sp->Parameters.DeviceIoControl.IoControlCode) {
    case IOCTL_INTERNAL_KEYBOARD_CONNECT:
    case IOCTL_INTERNAL_MOUSE_CONNECT: {
        PCONNECT_DATA cd = Irp->UserBuffer;
        if (!cd || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(CONNECT_DATA)) {
            st = STATUS_BUFFER_TOO_SMALL;
            break;
        }
        cd->ClassDeviceObject = Dev;
        cd->ClassService = ClasspServiceCallback;
        info = sizeof(CONNECT_DATA);
        break;
    }
    case IOCTL_MOUSE_QUERY_ATTRIBUTES:
        if (!ext->IsMouse || sp->Parameters.DeviceIoControl.OutputBufferLength < sizeof(APX_MOUSE_ATTRIBUTES)) {
            st = STATUS_INVALID_DEVICE_REQUEST;
            break;
        }
        memcpy(Irp->UserBuffer, &ext->MouseAttributes, sizeof(APX_MOUSE_ATTRIBUTES));
        info = sizeof(APX_MOUSE_ATTRIBUTES);
        break;
    case IOCTL_INTERNAL_MOUSE_SET_ATTRIBUTES:
        if (!ext->IsMouse || sp->Parameters.DeviceIoControl.InputBufferLength < sizeof(APX_MOUSE_ATTRIBUTES)) {
            st = STATUS_INVALID_DEVICE_REQUEST;
            break;
        }
        memcpy(&ext->MouseAttributes, Irp->SystemBuffer, sizeof(APX_MOUSE_ATTRIBUTES));
        break;
    default:
        st = STATUS_INVALID_DEVICE_REQUEST;
    }
    Irp->IoStatus.Status = st;
    Irp->IoStatus.Information = info;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return st;
}

static NTSTATUS ClasspCreateClose(PDEVICE_OBJECT Dev, PIRP Irp)
{
    UNREFERENCED_PARAMETER(Dev);
    Irp->IoStatus.Status = STATUS_SUCCESS;
    IoCompleteRequest(Irp, IO_NO_INCREMENT);
    return STATUS_SUCCESS;
}

static NTSTATUS ClasspInitialize(PDRIVER_OBJECT Drv, BOOLEAN IsMouse)
{
    PDEVICE_OBJECT dev;
    NTSTATUS st = IoCreateDevice(Drv, sizeof(CLASS_EXTENSION),
                                 IsMouse ? POINTER_CLASS_NAME : KEYBOARD_CLASS_NAME,
                                 IsMouse ? FILE_DEVICE_MOUSE : FILE_DEVICE_KEYBOARD, 0, FALSE, &dev);
    if (!NT_SUCCESS(st)) return st;
    strcpy(dev->Description, IsMouse ? "Mouse class device" : "Keyboard class device");
    PCLASS_EXTENSION ext = dev->DeviceExtension;
    ext->IsMouse = IsMouse;
    ext->RecordSize = IsMouse ? sizeof(MOUSE_INPUT_DATA) : sizeof(KEYBOARD_INPUT_DATA);
    ext->Capacity = IsMouse ? 256 : 1024;          /* room for a burst of typed or pasted keys */
    ext->Ring = ExAllocatePoolZero(NonPagedPool, ext->Capacity * ext->RecordSize, IsMouse ? 'CuoM' : 'CdbK');
    if (!ext->Ring) return STATUS_INSUFFICIENT_RESOURCES;
    InitializeListHead(&ext->PendingIrps);
    KeInitializeDpc(&ext->CompletionDpc, ClasspCompletionDpc, ext);
    strcpy(ext->MouseAttributes.PortName, "none");
    Drv->MajorFunction[IRP_MJ_CREATE] = ClasspCreateClose;
    Drv->MajorFunction[IRP_MJ_CLOSE] = ClasspCreateClose;
    Drv->MajorFunction[IRP_MJ_READ] = ClasspRead;
    Drv->MajorFunction[IRP_MJ_DEVICE_CONTROL] = ClasspDeviceControl;
    Drv->MajorFunction[IRP_MJ_INTERNAL_DEVICE_CONTROL] = ClasspDeviceControl;
    return STATUS_SUCCESS;
}

NTSTATUS KbdClassDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    return ClasspInitialize(Drv, FALSE);
}

NTSTATUS MouClassDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    return ClasspInitialize(Drv, TRUE);
}

NTSTATUS InpConnectToClass(PCWSTR ClassName, PCONNECT_DATA Connect)
{
    PDEVICE_OBJECT cls;
    NTSTATUS st = IoGetDeviceObjectPointer(ClassName, &cls);
    if (!NT_SUCCESS(st)) return st;
    st = IoSyncDeviceControl(cls, cls->DeviceType == FILE_DEVICE_MOUSE ? IOCTL_INTERNAL_MOUSE_CONNECT
                                                                        : IOCTL_INTERNAL_KEYBOARD_CONNECT,
                             NULL, 0, Connect, sizeof(CONNECT_DATA), NULL);
    ObDereferenceObject(cls);
    return st;
}
