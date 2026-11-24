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

/* ------------------------------------------------------------ Apex Firewall (firewall.c, Milestone 38)
   Connections and datagrams from other computers reach only the ports a rule allows; replies to
   what this computer sent always get through, and so does everything from itself. */
typedef struct _NET_FW_RULE {
    USHORT Port;
    UCHAR Protocol;                 /* 6 TCP, 17 UDP, 0 both */
    BOOLEAN Allow;
    CHAR Name[56];
} NET_FW_RULE;
#define NET_FW_MAX_RULES 64
extern BOOLEAN NetFwEnabled;
extern BOOLEAN NetFwAllowPing;
extern ULONG NetFwBlocked;
/* a program started listening on a port no rule mentions (the desktop asks: allow or keep blocking) */
typedef VOID (*NET_FW_LISTEN_HOOK)(UCHAR Protocol, USHORT Port);
extern NET_FW_LISTEN_HOOK NetFwListenHook;
BOOLEAN  NetFwAllowTcp(ULONG Remote, USHORT LocalPort);       /* a SYN came in */
BOOLEAN  NetFwAllowUdp(ULONG Remote, USHORT LocalPort);
BOOLEAN  NetFwAllowPingFrom(ULONG Remote);
VOID     NetFwUdpSent(USHORT LocalPort);                      /* replies to it are let in for 2 minutes */
VOID     NetFwListening(UCHAR Protocol, USHORT Port);
ULONG    NetFwRuleCount(VOID);
BOOLEAN  NetFwGetRule(ULONG Index, NET_FW_RULE *Out);
BOOLEAN  NetFwSetRule(const NET_FW_RULE *Rule);              /* adds, or replaces the one for the same port and protocol */
BOOLEAN  NetFwRemoveRule(ULONG Index);

/* ------------------------------------------------------------ Wi-Fi (wlan.c, Milestone 25)
   WPA2-Personal (and open networks) for any wireless adapter that registers here: a simulated one
   (F8, "Start with simulated Wi-Fi") until a real chip's driver can join networks. */
typedef enum { WLAN_NO_ADAPTER, WLAN_RADIO_OFF, WLAN_DISCONNECTED, WLAN_SCANNING, WLAN_ASSOCIATING,
               WLAN_AUTHENTICATING, WLAN_CONNECTED } WLAN_STATE;
enum { WLAN_SEC_OPEN, WLAN_SEC_WEP, WLAN_SEC_WPA2_PSK, WLAN_SEC_WPA3, WLAN_SEC_ENTERPRISE };
extern PCSTR const WlanSecurityNames[5];   /* "Open", "WEP", "WPA2-Personal" ... */
typedef struct _WLAN_NETWORK {
    CHAR Ssid[33];
    UCHAR Bssid[6];
    UCHAR Security;                 /* WLAN_SEC_* */
    UCHAR Channel;
    LONG Rssi;                      /* dBm */
    ULONG Bars;                     /* 0 - 5 */
    BOOLEAN Saved;                  /* a profile remembers it */
} WLAN_NETWORK;
typedef struct _WLAN_STATUS {
    WLAN_STATE State;
    CHAR AdapterName[64];
    CHAR HardwareNote[160];         /* a card found that can't be used yet, and why */
    CHAR Ssid[33];
    ULONG Bars;
    BOOLEAN Simulated;
    NTSTATUS LastError;             /* why the last connection failed (STATUS_WRONG_PASSWORD ...) */
    CHAR Message[96];               /* ... in words, for the network chooser */
} WLAN_STATUS;
/* what a wireless driver gives the stack (it hands 802.3 frames to NetIndicateReceive itself) */
typedef struct _WLAN_ADAPTER {
    CHAR Name[64];
    BOOLEAN Simulated;
    PVOID Context;
    NTSTATUS (*Scan)(struct _WLAN_ADAPTER *A);                                     /* results: WlanIndicateScanResult/Done */
    NTSTATUS (*Associate)(struct _WLAN_ADAPTER *A, const WLAN_NETWORK *Net);       /* then WlanIndicateAssociated */
    VOID     (*Disassociate)(struct _WLAN_ADAPTER *A);
    NTSTATUS (*SendEapol)(struct _WLAN_ADAPTER *A, PVOID Frame, ULONG Length);     /* an 802.1X frame, unencrypted */
    NTSTATUS (*SetKey)(struct _WLAN_ADAPTER *A, BOOLEAN Group, ULONG KeyIndex, const UCHAR *Key, ULONG KeyLength);
    PNET_ADAPTER Net;               /* the Ethernet-like side the IP stack sends through */
} WLAN_ADAPTER, *PWLAN_ADAPTER;
NTSTATUS WlanRegisterAdapter(PWLAN_ADAPTER Adapter);
VOID     WlanNoteHardware(PCSTR Name, PCSTR Note);              /* a card that was found but can't be used */
VOID     WlanIndicateScanResult(PWLAN_ADAPTER A, const WLAN_NETWORK *Net);
VOID     WlanIndicateScanDone(PWLAN_ADAPTER A);
VOID     WlanIndicateAssociated(PWLAN_ADAPTER A, const UCHAR *Bssid);
VOID     WlanIndicateDisconnected(PWLAN_ADAPTER A);
VOID     WlanIndicateEapol(PWLAN_ADAPTER A, PVOID Frame, ULONG Length);
BOOLEAN  WlanEapolFromNet(PVOID Frame, ULONG Length);           /* net.c: an EtherType 0x888E frame */
VOID     WlanInitialize(VOID);
VOID     IwlProbe(VOID);                                         /* drivers/net/iwlwifi.c */
VOID     WlanQueryStatus(WLAN_STATUS *Out);
ULONG    WlanGetNetworks(WLAN_NETWORK *Out, ULONG Max);         /* strongest first */
NTSTATUS WlanScan(VOID);
BOOLEAN  WlanHasProfile(PCSTR Ssid);
NTSTATUS WlanConnect(PCSTR Ssid, PCSTR Passphrase, BOOLEAN Remember);   /* Passphrase NULL: the saved profile's key */
VOID     WlanRememberOpen(PCSTR Ssid);
VOID     WlanForget(PCSTR Ssid);
VOID     WlanDisconnect(VOID);
extern ULONG WlanGeneration;                                     /* bumped when anything shown changed */
/* the crypto (checked against the 802.11i test vectors in the self-tests) */
VOID     WlanPassphraseToPmk(PCSTR Passphrase, PCSTR Ssid, UCHAR Pmk[32]);
VOID     WlanPrf(const UCHAR *Key, ULONG KeyLength, PCSTR Label, const UCHAR *Data, ULONG DataLength, PUCHAR Out, ULONG OutLength);
BOOLEAN  WlanAesWrap(const UCHAR *Kek, const UCHAR *In, ULONG Length, PUCHAR Out);
BOOLEAN  WlanAesUnwrap(const UCHAR *Kek, const UCHAR *In, ULONG Length, PUCHAR Out);
#define STATUS_WRONG_PASSWORD       ((NTSTATUS)0xC000006A)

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
NTSTATUS NetTcpListenEx(USHORT Port, BOOLEAN AskFirewall, PNET_LISTENER *Listener);   /* AskFirewall: the prompt for a port with no rule */
/* the next connection (STATUS_IO_TIMEOUT when none came); RemoteAddress may be NULL */
NTSTATUS NetTcpAccept(PNET_LISTENER Listener, ULONG TimeoutMs, PNET_SOCKET *Socket, PULONG RemoteAddress);
VOID     NetTcpStopListening(PNET_LISTENER Listener);

/* px64's sockets (Milestone 39): without waiting; Notify runs on the network's thread with its
   lock held whenever something changes - wake someone and return */
typedef VOID (*NET_TCP_NOTIFY)(PVOID Context);
NTSTATUS NetTcpConnectStart(ULONG Address, USHORT Port, PNET_SOCKET *Socket);
NTSTATUS NetTcpStatus(PNET_SOCKET Socket);   /* STATUS_PENDING: still connecting; STATUS_SUCCESS: open */
VOID     NetTcpSetNotify(PNET_SOCKET Socket, NET_TCP_NOTIFY Notify, PVOID Context);
BOOLEAN  NetTcpWritable(PNET_SOCKET Socket);
NTSTATUS NetTcpSendSome(PNET_SOCKET Socket, const VOID *Data, ULONG Length, PULONG Sent);
VOID     NetTcpShutdownSend(PNET_SOCKET Socket);
ULONG    NetTcpPending(PNET_SOCKET Socket);
VOID     NetTcpEndpoints(PNET_SOCKET Socket, PULONG LocalIp, PUSHORT LocalPort, PULONG RemoteIp, PUSHORT RemotePort);
VOID     NetTcpListenerSetNotify(PNET_LISTENER Listener, NET_TCP_NOTIFY Notify, PVOID Context);
BOOLEAN  NetTcpAcceptReady(PNET_LISTENER Listener);
USHORT   NetTcpListenerPort(PNET_LISTENER Listener);   /* Listen with port 0 picks one */
/* UDP with a context, for px64's datagram sockets; Port 0 picks a free one */
typedef VOID (*NET_UDP_HANDLER_EX)(PVOID Context, ULONG Source, USHORT SourcePort, PUCHAR Data, ULONG Length);
NTSTATUS NetUdpBindEx(PUSHORT Port, BOOLEAN AskFirewall, NET_UDP_HANDLER_EX Handler, PVOID Context);
VOID     NetUdpUnbindEx(USHORT Port);
NTSTATUS NetUdpSendEx(ULONG Destination, USHORT SourcePort, USHORT DestinationPort, PVOID Data, ULONG Length);   /* takes the lock */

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
