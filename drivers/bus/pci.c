/*
 * pci.c - PCI bus driver: enumerates the bus and creates a device object
 * per function (\Device\NTPNP_PCI0001 ...), the way NT's pci.sys names
 * its physical device objects.
 */
#include "../../kernel/inc/apex.h"

#define PCI_MAX_DEVICES 48

PCI_DEVICE_INFO PciDevices[PCI_MAX_DEVICES];
ULONG PciDeviceCount;

static PCSTR PciVendorName(USHORT v)
{
    switch (v) {
    case 0x8086: return "Intel";
    case 0x80EE: return "Virtual machine";
    case 0x1022: return "AMD";
    case 0x10EC: return "Realtek";
    case 0x1274: return "Ensoniq";
    case 0x1234: return "Bochs";
    case 0x15AD: return "VMware";
    case 0x106B: return "Apple";
    case 0x1AF4: return "VirtIO";
    case 0x1013: return "Cirrus";
    default: return "PCI";
    }
}

NTSTATUS PciDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Reg);
    ULONG n = HalPciEnumerate(PciDevices, PCI_MAX_DEVICES);
    PciDeviceCount = MIN(n, (ULONG)PCI_MAX_DEVICES);
    for (ULONG i = 0; i < PciDeviceCount; i++) {
        PPCI_DEVICE_INFO d = &PciDevices[i];
        WCHAR name[40];
        CHAR a[40];
        _snprintf(a, sizeof(a), "\\Device\\NTPNP_PCI%04u", i + 1);
        RtlAnsiToUnicode(name, ARRAYSIZE(name), a);
        PDEVICE_OBJECT dev;
        if (NT_SUCCESS(IoCreateDevice(Drv, 0, name, FILE_DEVICE_BUS_EXTENDER, 0, FALSE, &dev)))
            _snprintf(dev->Description, sizeof(dev->Description), "%s %s (%04x:%04x)",
                      PciVendorName(d->VendorId), HalPciClassName(d->ClassCode, d->SubClass),
                      d->VendorId, d->DeviceId);
        DbgPrint("Pci: %02x:%02x.%x %04x:%04x class %02x.%02x irq %u  %s\n",
                 d->Bus, d->Device, d->Function, d->VendorId, d->DeviceId,
                 d->ClassCode, d->SubClass, d->InterruptLine,
                 HalPciClassName(d->ClassCode, d->SubClass));
    }
    return STATUS_SUCCESS;
}
