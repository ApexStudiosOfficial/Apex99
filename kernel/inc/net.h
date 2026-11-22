/*
 * net.h - networking: the network adapter (miniport) interface, the TCP/IP
 * stack (kernel/net, the counterpart of tcpip.sys) and its kernel socket API
 * (what AFD/Winsock give programs on NT).
 *
 * IPv4 addresses are ULONGs in host order: 192.168.1.2 is 0xC0A80102.
 */
#pragma once

/* ------------------------------------------------------------ adapters (NDIS-like miniports) */
typedef struct _NET_ADAPTER {
    CHAR Name[48];
    UCHAR Mac[6];
    BOOLEAN LinkUp;
    ULONG Irq;
    PVOID Context;
    /* called with the stack's lock held, from any thread */
    NTSTATUS (*Send)(struct _NET_ADAPTER *Adapter, PVOID Frame, ULONG Length);
    /* takes the received frames off the card and hands them to NetIndicateReceive */
    VOID     (*Poll)(struct _NET_ADAPTER *Adapter);
    /* statistics */
    ULONG TxPackets, RxPackets, TxErrors;
    ULONGLONG TxBytes, RxBytes;
} NET_ADAPTER, *PNET_ADAPTER;

NTSTATUS NetRegisterAdapter(PNET_ADAPTER Adapter);
VOID     NetIndicateReceive(PNET_ADAPTER Adapter, PVOID Frame, ULONG Length);
VOID     NetSignal(VOID);                    /* from an ISR: there's work for the stack */

/* the miniports */
BOOLEAN  Ne2kStart(PPCI_DEVICE_INFO Pci);
BOOLEAN  PcnetStart(PPCI_DEVICE_INFO Pci);
BOOLEAN  E1000Start(PPCI_DEVICE_INFO Pci);
BOOLEAN  E1000Supports(USHORT DeviceId);
BOOLEAN  IgbStart(PPCI_DEVICE_INFO Pci);          /* Intel I225/I226, I210/I211, I350, 8257x (Milestone 35) */
BOOLEAN  IgbSupports(USHORT DeviceId);
BOOLEAN  RtlStart(PPCI_DEVICE_INFO Pci);          /* Realtek RTL8111/8168, 8125, 810x, 8169 (Milestone 35) */
BOOLEAN  RtlSupports(USHORT VendorId, USHORT DeviceId);
#ifndef KeMemoryBarrier
#define KeMemoryBarrier() __sync_synchronize()
#endif

/* ------------------------------------------------------------ configuration */
typedef struct _NET_CONFIG {
    BOOLEAN Present;            /* a network adapter was found */
    BOOLEAN LinkUp;
    BOOLEAN Configured;         /* DHCP gave us an address */
    BOOLEAN Wireless;           /* the address and the traffic are on Wi-Fi (Present/LinkUp/AdapterName stay the wired adapter's) */
    CHAR AdapterName[48];
    UCHAR Mac[6];
    ULONG Address, Mask, Gateway, Dns[2], DhcpServer;
    ULONG LeaseSeconds;
    ULONGLONG LeaseObtained;    /* tick count */
    ULONG TxPackets, RxPackets;
    ULONGLONG TxBytes, RxBytes;
} NET_CONFIG;

VOID     NetQueryConfig(NET_CONFIG *Out);
VOID     NetSetWireless(PVOID WifiAdapter, BOOLEAN Connected);   /* wlan.c: Wi-Fi joined or left */
NTSTATUS NetRenew(VOID);                     /* ipconfig /renew */
extern ULONG NetGeneration;                  /* bumped when the configuration changes */

/* ------------------------------------------------------------ names and ping */
NTSTATUS NetResolve(PCSTR Host, PULONG Address, ULONG TimeoutMs);
NTSTATUS NetPing(ULONG Address, USHORT Sequence, ULONG TimeoutMs, PULONG RoundTripMs, PUCHAR Ttl);
BOOLEAN  NetParseAddress(PCSTR Text, PULONG Address);
VOID     NetFormatAddress(ULONG Address, PCHAR Out);   /* 16 bytes */

/* ------------------------------------------------------------ TCP */
typedef struct _NET_SOCKET *PNET_SOCKET;
/* UDP for programs (Milestone 32): the handler runs on the network's thread - copy and return */
typedef VOID (*NET_UDP_HANDLER)(ULONG Source, USHORT SourcePort, PUCHAR Data, ULONG Length);
NTSTATUS NetUdpBind(USHORT Port, NET_UDP_HANDLER Handler);      /* NULL stops listening */
NTSTATUS NetUdpSend(ULONG Destination, USHORT SourcePort, USHORT DestinationPort, PVOID Data, ULONG Length);
ULONG    NetBroadcastAddress(VOID);              /* this network's broadcast address */
NTSTATUS NetTcpConnect(ULONG Address, USHORT Port, ULONG TimeoutMs, PNET_SOCKET *Socket);
/* blocks until all of it is in the send buffer */
NTSTATUS NetTcpSend(PNET_SOCKET Socket, const VOID *Data, ULONG Length, ULONG TimeoutMs);
/* *Got = 0 with STATUS_SUCCESS: the other side closed the connection */
NTSTATUS NetTcpRecv(PNET_SOCKET Socket, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs);
BOOLEAN  NetTcpReadable(PNET_SOCKET Socket);  /* Recv wouldn't wait */
VOID     NetTcpClose(PNET_SOCKET Socket);     /* the socket can't be used afterwards */
VOID     NetTcpAbort(PNET_SOCKET Socket);     /* reset, from another thread too: wakes a blocked Recv */
/* servers: connections coming in to a port (Apex Server's services) */
typedef struct _NET_LISTENER *PNET_LISTENER;
NTSTATUS NetTcpListen(USHORT Port, PNET_LISTENER *Listener);
/* the next connection (STATUS_IO_TIMEOUT when none came); RemoteAddress may be NULL */
NTSTATUS NetTcpAccept(PNET_LISTENER Listener, ULONG TimeoutMs, PNET_SOCKET *Socket, PULONG RemoteAddress);
VOID     NetTcpStopListening(PNET_LISTENER Listener);

/* ------------------------------------------------------------ TLS (BearSSL) over TCP */
typedef struct _NET_TLS *PNET_TLS;
NTSTATUS NetTlsConnect(PCSTR Host, ULONG Address, USHORT Port, ULONG TimeoutMs, PNET_TLS *Tls);
NTSTATUS NetTlsSend(PNET_TLS Tls, const VOID *Data, ULONG Length, ULONG TimeoutMs);
NTSTATUS NetTlsRecv(PNET_TLS Tls, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs);
VOID     NetTlsClose(PNET_TLS Tls);
VOID     NetTlsAbort(PNET_TLS Tls);
PCSTR    NetTlsLastError(PNET_TLS Tls);

#define STATUS_CONNECTION_REFUSED   ((NTSTATUS)0xC0000236)
#define STATUS_ADDRESS_ALREADY_EXISTS ((NTSTATUS)0xC000020A)
#define STATUS_CONNECTION_RESET     ((NTSTATUS)0xC000020D)
#define STATUS_HOST_UNREACHABLE     ((NTSTATUS)0xC000023D)
#define STATUS_NETWORK_UNREACHABLE  ((NTSTATUS)0xC000023C)
#define STATUS_BAD_NETWORK_NAME     ((NTSTATUS)0xC00000CC)
#define STATUS_INVALID_CERTIFICATE  ((NTSTATUS)0xC0000413)
