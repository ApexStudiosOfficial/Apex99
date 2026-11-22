/*
 * usb.h - the small USB stack: host controller drivers (ehci.c, ohci.c) and
 * the mass storage class driver with the bus logic (usbstor.c).
 *
 * Everything is polled: there is one USB thread that watches the root hub
 * ports, and transfers are started and then waited for. No hubs yet: a USB
 * drive has to be plugged straight into the computer (in VirtualBox every
 * device is, so that's fine there).
 */
#pragma once
#include "../../kernel/inc/apex.h"

#define STATUS_USB_STALL ((NTSTATUS)0xC0010004)    /* the device said no (endpoint halted) */

enum { USB_SPEED_FULL = 0, USB_SPEED_LOW = 1, USB_SPEED_HIGH = 2 };   /* EHCI's numbering */

#define USB_MAX_TRANSFER 0x10000                     /* bytes per Bulk() call */

typedef struct _USB_HC USB_HC, *PUSB_HC;

typedef struct _USB_DEVICE {
    PUSB_HC Hc;
    UCHAR Port, Address, Speed;
    USHORT MaxPacket0;
} USB_DEVICE, *PUSB_DEVICE;

struct _USB_HC {
    PCSTR Name;                                      /* "EHCI", "OHCI" */
    ULONG Ports;
    PVOID Context;
    UCHAR NextAddress;
    /* TRUE when something is plugged in; *Changed: it was plugged or unplugged since the last look */
    BOOLEAN  (*PortConnected)(PUSB_HC Hc, ULONG Port, PBOOLEAN Changed);
    /* reset and enable the port; FALSE when the device isn't for this controller */
    BOOLEAN  (*PortReset)(PUSB_HC Hc, ULONG Port, PUCHAR Speed);
    /* a control transfer on endpoint 0 (Setup is the 8-byte request) */
    NTSTATUS (*Control)(PUSB_HC Hc, PUSB_DEVICE Dev, const UCHAR *Setup, PVOID Data, ULONG Length, PULONG Got);
    /* a bulk transfer; Endpoint has 0x80 set for IN; *Toggle is the data toggle, kept up to date */
    NTSTATUS (*Bulk)(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, PUCHAR Toggle,
                     PVOID Data, ULONG Length, PULONG Got, ULONG TimeoutMs);
};

PUSB_HC EhciStart(PPCI_DEVICE_INFO Pci);
PUSB_HC OhciStart(PPCI_DEVICE_INFO Pci);

/* small helpers for the controller drivers */
static inline ULONG UsbPhys(PVOID p) { return (ULONG)MmGetPhysicalAddress(p); }
static inline VOID UsbBarrier(VOID) { __asm__ volatile("lock; addl $0,(%%esp)" ::: "memory"); }
