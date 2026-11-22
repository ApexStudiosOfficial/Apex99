/*
 * usb.h - the USB stack (Milestone 23): host controller drivers (xhci.c, ehci.c, ohci.c), the bus
 * with its hubs (usb.c), and the class drivers: mass storage (usbstor.c) and HID keyboards, mice
 * and game controllers (usbhid.c).
 *
 * Everything is polled. The USB thread (usb.c) watches the root hub ports and the hubs' ports,
 * gives each new device an address and its configuration, and hands it to the first class driver
 * that wants it. One lock (UsbLock) keeps transfers to one at a time, from every thread.
 */
#pragma once
#include "../../kernel/inc/apex.h"

#define STATUS_USB_STALL ((NTSTATUS)0xC0010004)    /* the device said no (endpoint halted) */

enum { USB_SPEED_FULL = 0, USB_SPEED_LOW = 1, USB_SPEED_HIGH = 2, USB_SPEED_SUPER = 3 };   /* EHCI's numbering, then SuperSpeed */

#define USB_MAX_TRANSFER 0x10000                     /* bytes per Bulk() call */
#define USB_MAX_DEVICES  32
#define USB_MAX_HUB_PORTS 15

typedef struct _USB_HC USB_HC, *PUSB_HC;
typedef struct _USB_DEVICE USB_DEVICE, *PUSB_DEVICE;
typedef struct _USB_CLASS USB_CLASS;

struct _USB_DEVICE {
    PUSB_HC Hc;
    UCHAR Port, Address, Speed;     /* Port: the root hub port (0-based) it's on, through any hubs */
    USHORT MaxPacket0;
    /* behind a hub */
    PUSB_DEVICE Parent;             /* NULL on a root port */
    UCHAR HubPort;                  /* 1-based port of the parent hub */
    UCHAR TtAddress, TtPort;        /* a full/low-speed device behind a high-speed hub: its transaction translator */
    ULONG Route;                    /* xHCI's route string */
    UCHAR Depth;
    /* what it is */
    USHORT Vid, Pid;
    UCHAR Class, SubClass, Protocol;
    PUCHAR Config;                  /* the whole configuration descriptor */
    ULONG ConfigLength;
    UCHAR ConfigValue;
    CHAR Product[64];
    /* the host controller's own data (xHCI: the slot) */
    ULONG Slot;
    PVOID HcData;
    /* the class driver that has it */
    const USB_CLASS *Driver;
    PVOID DriverData;
    BOOLEAN Present;
    /* a hub */
    BOOLEAN IsHub;
    UCHAR HubPorts;
    UCHAR HubEp, HubMps;
    PVOID HubPipe;
    PUSB_DEVICE Children[USB_MAX_HUB_PORTS];
    BOOLEAN ChildTried[USB_MAX_HUB_PORTS];
};

struct _USB_HC {
    PCSTR Name;                                      /* "xHCI", "EHCI", "OHCI" */
    ULONG Ports;
    PVOID Context;
    UCHAR NextAddress;
    /* TRUE when something is plugged in; *Changed: it was plugged or unplugged since the last look */
    BOOLEAN  (*PortConnected)(PUSB_HC Hc, ULONG Port, PBOOLEAN Changed);
    /* reset and enable the port; FALSE when the device isn't for this controller */
    BOOLEAN  (*PortReset)(PUSB_HC Hc, ULONG Port, PUCHAR Speed);
    /* xHCI: the controller gives the address (Enable Slot, Address Device); NULL: SET_ADDRESS as usual */
    NTSTATUS (*Address)(PUSB_HC Hc, PUSB_DEVICE Dev);
    VOID     (*Release)(PUSB_HC Hc, PUSB_DEVICE Dev);   /* the device is gone */
    /* xHCI: the endpoints of the configuration that was set, and a hub's details */
    NTSTATUS (*Configure)(PUSB_HC Hc, PUSB_DEVICE Dev);
    NTSTATUS (*SetHub)(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Ports, UCHAR ThinkTime, BOOLEAN MultiTt);
    /* a control transfer on endpoint 0 (Setup is the 8-byte request) */
    NTSTATUS (*Control)(PUSB_HC Hc, PUSB_DEVICE Dev, const UCHAR *Setup, PVOID Data, ULONG Length, PULONG Got);
    /* a bulk transfer; Endpoint has 0x80 set for IN; *Toggle is the data toggle, kept up to date */
    NTSTATUS (*Bulk)(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, PUCHAR Toggle,
                     PVOID Data, ULONG Length, PULONG Got, ULONG TimeoutMs);
    /* interrupt IN endpoints (keyboards, mice, pads, hubs): opened once, then polled. IntrPoll returns
       STATUS_PENDING while nothing came, STATUS_SUCCESS with a report (and starts the next one) */
    PVOID    (*IntrOpen)(PUSB_HC Hc, PUSB_DEVICE Dev, UCHAR Endpoint, USHORT MaxPacket, UCHAR Interval, ULONG Length);
    NTSTATUS (*IntrPoll)(PUSB_HC Hc, PVOID Pipe, PVOID Data, PULONG Got);
    VOID     (*IntrClose)(PUSB_HC Hc, PVOID Pipe);
};

/* class drivers */
struct _USB_CLASS {
    PCSTR Name;
    BOOLEAN  (*Wants)(PUSB_DEVICE Dev);              /* looks at Dev->Config */
    NTSTATUS (*Attach)(PUSB_DEVICE Dev);             /* after SET_CONFIGURATION */
    VOID     (*Detach)(PUSB_DEVICE Dev);             /* unplugged (UsbLock held) */
};

extern FAST_MUTEX UsbLock;
extern PUCHAR UsbScratch;                            /* 4 KB below 4 GB, for descriptors (UsbLock held) */
NTSTATUS UsbRequest(PUSB_DEVICE Dev, UCHAR Type, UCHAR Req, USHORT Value, USHORT Index, PVOID Data, USHORT Length, PULONG Got);
NTSTATUS UsbClearHalt(PUSB_DEVICE Dev, UCHAR Endpoint);
/* the interface descriptor of the given class in the configuration, or NULL */
PUCHAR   UsbFindInterface(PUSB_DEVICE Dev, UCHAR Class, LONG SubClass, LONG Protocol);
/* the next endpoint descriptor after Interface (before the next interface), of the given type and direction */
PUCHAR   UsbFindEndpoint(PUSB_DEVICE Dev, PUCHAR Interface, UCHAR Type, BOOLEAN In);

PUSB_HC XhciStart(PPCI_DEVICE_INFO Pci);
PUSB_HC EhciStart(PPCI_DEVICE_INFO Pci);
PUSB_HC OhciStart(PPCI_DEVICE_INFO Pci);

extern const USB_CLASS UsbStorClass, UsbHidClass;
VOID UsbStorInitialize(PDRIVER_OBJECT Driver);
VOID UsbStorService(VOID);                           /* the USB thread, now and then: media changes */
VOID UsbHidStart(VOID);                              /* the HID thread: reports to the keyboard and mouse classes */

/* small helpers for the controller drivers */
static inline ULONG UsbPhys(PVOID p) { return (ULONG)MmGetPhysicalAddress(p); }
static inline VOID UsbBarrier(VOID) { __sync_synchronize(); }
