/*
 * net.c - the TCP/IP stack's core (tcpip.sys): the network thread, Ethernet,
 * ARP, IPv4, ICMP (ping), UDP, the DHCP client and the DNS resolver.
 * TCP is in tcp.c.
 *
 * One thread ("Tcpip") takes frames off the adapters and runs the timers;
 * the protocol state is guarded by one lock (NetLock), which the socket
 * calls take too. Programs block on events, never on the lock for long.
 */
#include "netp.h"

FAST_MUTEX NetLock;
static KEVENT NetWake;
PNET_ADAPTER NetAdapter;             /* the one interface we use */
NET_CONFIG NetCfg;
ULONG NetGeneration;
static BOOLEAN NetStarted;
static ULONG NetSeed;

ULONG NetRandom(VOID) { NetSeed = NetSeed * 1103515245u + 12345u + (ULONG)KeQueryTickCount(); return NetSeed >> 4 ^ NetSeed << 7; }

/* ================================================================ helpers */
USHORT NetChecksum(const VOID *Data, ULONG Length, ULONG Sum)
{
    const UCHAR *p = Data;
    while (Length > 1) { Sum += (p[0] << 8) | p[1]; p += 2; Length -= 2; }
    if (Length) Sum += p[0] << 8;
    while (Sum >> 16) Sum = (Sum & 0xFFFF) + (Sum >> 16);
    return (USHORT)~Sum;
}

ULONG NetPseudoSum(ULONG Src, ULONG Dst, UCHAR Proto, ULONG Length)
{
    return (Src >> 16) + (Src & 0xFFFF) + (Dst >> 16) + (Dst & 0xFFFF) + Proto + Length;
}

BOOLEAN NetParseAddress(PCSTR t, PULONG Address)
{
    ULONG a = 0;
    for (int i = 0; i < 4; i++) {
        if (*t < '0' || *t > '9') return FALSE;
        ULONG v = 0;
        int digits = 0;
        while (*t >= '0' && *t <= '9' && digits < 4) { v = v * 10 + (ULONG)(*t++ - '0'); digits++; }
        if (v > 255) return FALSE;
        a = a << 8 | v;
        if (i < 3) { if (*t != '.') return FALSE; t++; }
    }
    if (*t) return FALSE;
    *Address = a;
    return TRUE;
}

VOID NetFormatAddress(ULONG a, PCHAR Out)
{
    _snprintf(Out, 16, "%u.%u.%u.%u", a >> 24, (a >> 16) & 255, (a >> 8) & 255, a & 255);
}

/* ================================================================ adapters */
VOID NetSignal(VOID) { KeSetEvent(&NetWake, 0, FALSE); }

NTSTATUS NetRegisterAdapter(PNET_ADAPTER Adapter)
{
    if (NetAdapter) return STATUS_OBJECT_NAME_COLLISION;     /* one interface is enough */
    NetAdapter = Adapter;
    NetCfg.Present = TRUE;
    NetCfg.LinkUp = Adapter->LinkUp;
    strncpy(NetCfg.AdapterName, Adapter->Name, sizeof(NetCfg.AdapterName) - 1);
    memcpy(NetCfg.Mac, Adapter->Mac, 6);
    DbgPrint("Net: %s, MAC %02x:%02x:%02x:%02x:%02x:%02x\n", Adapter->Name, Adapter->Mac[0], Adapter->Mac[1],
             Adapter->Mac[2], Adapter->Mac[3], Adapter->Mac[4], Adapter->Mac[5]);
    NetGeneration++;
    return STATUS_SUCCESS;
}

static PNET_ADAPTER NetWired;           /* the wired adapter while Wi-Fi has the traffic (NetSetWireless) */

VOID NetQueryConfig(NET_CONFIG *Out)
{
    *Out = NetCfg;
    if (NetCfg.Wireless) {
        Out->LinkUp = NetWired && NetWired->LinkUp;
        if (NetAdapter) { Out->TxPackets = NetAdapter->TxPackets; Out->RxPackets = NetAdapter->RxPackets; Out->TxBytes = NetAdapter->TxBytes; Out->RxBytes = NetAdapter->RxBytes; }
    } else if (NetAdapter) {
        Out->LinkUp = NetAdapter->LinkUp;
        Out->TxPackets = NetAdapter->TxPackets;
        Out->RxPackets = NetAdapter->RxPackets;
        Out->TxBytes = NetAdapter->TxBytes;
        Out->RxBytes = NetAdapter->RxBytes;
    }
}

NTSTATUS NetSendFrame(const UCHAR *Dst, USHORT Type, PVOID Payload, ULONG Length)
{
    if (!NetAdapter) return STATUS_NETWORK_UNREACHABLE;
    UCHAR frame[1514];
    if (Length > 1500) return STATUS_INVALID_PARAMETER;
    memcpy(frame, Dst, 6);
    memcpy(frame + 6, NetAdapter->Mac, 6);
    frame[12] = (UCHAR)(Type >> 8);
    frame[13] = (UCHAR)Type;
    memcpy(frame + 14, Payload, Length);
    ULONG n = 14 + Length;
    if (n < 60) { memset(frame + n, 0, 60 - n); n = 60; }
    NTSTATUS st = NetAdapter->Send(NetAdapter, frame, n);
    if (NT_SUCCESS(st)) { NetAdapter->TxPackets++; NetAdapter->TxBytes += n; }
    else NetAdapter->TxErrors++;
    return st;
}

/* ================================================================ ARP */
#define ARP_ENTRIES 32
static struct {
    ULONG Ip;
    UCHAR Mac[6];
    BOOLEAN Valid;
    ULONGLONG Time, AskedAt;
    UCHAR Pending[1500];        /* one IP packet waiting for the answer */
    ULONG PendingLength;
} Arp[ARP_ENTRIES];

static const UCHAR Broadcast[6] = { 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF };

static VOID ArpSend(USHORT Op, const UCHAR *DstMac, ULONG DstIp, const UCHAR *TargetMac)
{
    UCHAR p[28];
    p[0] = 0; p[1] = 1; p[2] = 8; p[3] = 0; p[4] = 6; p[5] = 4;
    p[6] = (UCHAR)(Op >> 8); p[7] = (UCHAR)Op;
    memcpy(p + 8, NetAdapter->Mac, 6);
    PUT32(p + 14, NetCfg.Address);
    memcpy(p + 18, TargetMac ? TargetMac : (const UCHAR *)"\0\0\0\0\0\0", 6);
    PUT32(p + 24, DstIp);
    NetSendFrame(DstMac, 0x0806, p, sizeof(p));
}

static int ArpFind(ULONG Ip)
{
    for (int i = 0; i < ARP_ENTRIES; i++) if (Arp[i].Ip == Ip && (Arp[i].Valid || Arp[i].AskedAt)) return i;
    return -1;
}

static int ArpSlot(ULONG Ip)
{
    int i = ArpFind(Ip);
    if (i >= 0) return i;
    int old = 0;
    for (i = 0; i < ARP_ENTRIES; i++) {
        if (!Arp[i].Valid && !Arp[i].AskedAt) { old = i; break; }
        if (Arp[i].Time < Arp[old].Time) old = i;
    }
    memset(&Arp[old], 0, FIELD_OFFSET(__typeof__(Arp[0]), Pending));
    Arp[old].PendingLength = 0;
    Arp[old].Ip = Ip;
    return old;
}

static VOID ArpLearn(ULONG Ip, const UCHAR *Mac)
{
    if (!Ip) return;
    int i = ArpSlot(Ip);
    memcpy(Arp[i].Mac, Mac, 6);
    Arp[i].Valid = TRUE;
    Arp[i].AskedAt = 0;
    Arp[i].Time = KeQueryTickCount();
    if (Arp[i].PendingLength) {
        NetSendFrame(Mac, 0x0800, Arp[i].Pending, Arp[i].PendingLength);
        Arp[i].PendingLength = 0;
    }
}

static VOID ArpInput(PUCHAR p, ULONG n)
{
    if (n < 28 || GET16(p) != 1 || GET16(p + 2) != 0x0800) return;
    USHORT op = GET16(p + 6);
    ULONG senderIp = GET32(p + 14), targetIp = GET32(p + 24);
    if (senderIp) ArpLearn(senderIp, p + 8);
    if (op == 1 && NetCfg.Address && targetIp == NetCfg.Address)
        ArpSend(2, p + 8, senderIp, p + 8);
}

/* ================================================================ IPv4 */
static USHORT IpId;

static BOOLEAN OnLink(ULONG Ip)
{
    return NetCfg.Mask && (Ip & NetCfg.Mask) == (NetCfg.Address & NetCfg.Mask);
}

/* Payload is the transport header and data */
/* ------------------------------------------------------------ loopback
   Packets to 127.x.x.x or to our own address go round inside the computer: queued here,
   delivered by the network thread (the sender holds NetLock, so not right away). */
typedef struct _LOOP_PKT { struct _LOOP_PKT *Next; ULONG Length; UCHAR Data[1]; } LOOP_PKT;
static LOOP_PKT *LoopHead, **LoopTail = &LoopHead;

BOOLEAN NetIsLocal(ULONG Dst) { return (Dst >> 24) == 127 || (NetCfg.Address && Dst == NetCfg.Address); }
ULONG NetSourceFor(ULONG Dst) { return (Dst >> 24) == 127 ? Dst : NetCfg.Address; }

static VOID IpInput(PUCHAR p, ULONG n);
static VOID LoopDeliver(VOID)
{
    for (int k = 0; k < 64 && LoopHead; k++) {
        LOOP_PKT *q = LoopHead;
        LoopHead = q->Next;
        if (!LoopHead) LoopTail = &LoopHead;
        IpInput(q->Data, q->Length);
        ExFreePool(q);
    }
}

NTSTATUS NetIpSend(ULONG Dst, UCHAR Proto, PVOID Payload, ULONG Length)
{
    if (!NetAdapter && !NetIsLocal(Dst)) return STATUS_NETWORK_UNREACHABLE;
    if (Length > 1480) return STATUS_INVALID_PARAMETER;
    UCHAR pkt[1500];
    PUCHAR h = pkt;
    h[0] = 0x45; h[1] = 0;
    PUT16(h + 2, (USHORT)(20 + Length));
    PUT16(h + 4, ++IpId);
    PUT16(h + 6, 0x4000);                    /* don't fragment */
    h[8] = 64; h[9] = Proto;
    PUT16(h + 10, 0);
    PUT32(h + 12, NetSourceFor(Dst));
    PUT32(h + 16, Dst);
    PUT16(h + 10, NetChecksum(h, 20, 0));
    memcpy(pkt + 20, Payload, Length);
    ULONG total = 20 + Length;
    if (NetIsLocal(Dst)) {
        LOOP_PKT *q = ExAllocatePoolWithTag(NonPagedPool, sizeof(LOOP_PKT) + total, 'pooL');
        if (!q) return STATUS_INSUFFICIENT_RESOURCES;
        q->Next = NULL;
        q->Length = total;
        memcpy(q->Data, pkt, total);
        *LoopTail = q;
        LoopTail = &q->Next;
        NetSignal();
        return STATUS_SUCCESS;
    }

    if (Dst == 0xFFFFFFFF || (NetCfg.Mask && (Dst | NetCfg.Mask) == 0xFFFFFFFF))
        return NetSendFrame(Broadcast, 0x0800, pkt, total);
    ULONG hop = OnLink(Dst) || !NetCfg.Gateway ? Dst : NetCfg.Gateway;
    int i = ArpFind(hop);
    if (i >= 0 && Arp[i].Valid) {
        Arp[i].Time = KeQueryTickCount();
        return NetSendFrame(Arp[i].Mac, 0x0800, pkt, total);
    }
    /* ask, and keep this packet until the answer comes */
    i = ArpSlot(hop);
    memcpy(Arp[i].Pending, pkt, total);
    Arp[i].PendingLength = total;
    if (!Arp[i].AskedAt || KeQueryTickCount() - Arp[i].AskedAt > 500) {
        Arp[i].AskedAt = KeQueryTickCount();
        Arp[i].Time = Arp[i].AskedAt;
        ArpSend(1, Broadcast, hop, NULL);
    }
    return STATUS_SUCCESS;
}

static VOID IcmpInput(ULONG Src, PUCHAR p, ULONG n, UCHAR Ttl);

static VOID IpInput(PUCHAR p, ULONG n)
{
    if (n < 20 || (p[0] >> 4) != 4) return;
    ULONG hl = (p[0] & 15) * 4, total = GET16(p + 2);
    if (hl < 20 || total > n || total < hl) return;
    if (NetChecksum(p, hl, 0) != 0) return;
    if (GET16(p + 6) & 0x3FFF) return;       /* fragments: not supported */
    ULONG src = GET32(p + 12), dst = GET32(p + 16);
    BOOLEAN forUs = dst == NetCfg.Address || dst == 0xFFFFFFFF || !NetCfg.Address || (dst >> 24) == 127 ||
                    (NetCfg.Mask && (dst | NetCfg.Mask) == 0xFFFFFFFF);
    if (!forUs) return;
    PUCHAR d = p + hl;
    ULONG len = total - hl;
    switch (p[9]) {
    case 1: IcmpInput(src, d, len, p[8]); break;
    case 6: NetTcpInput(src, dst, d, len); break;
    case 17: NetUdpInput(src, dst, d, len); break;
    }
}

/* ================================================================ ICMP */
static struct { BOOLEAN Waiting, Answered; ULONG Ip; USHORT Id, Seq; UCHAR Ttl; ULONGLONG Sent, Got; KEVENT Done; } Ping;

static VOID IcmpInput(ULONG Src, PUCHAR p, ULONG n, UCHAR Ttl)
{
    if (n < 8 || NetChecksum(p, n, 0) != 0) return;
    if (p[0] == 8 && !NetFwAllowPingFrom(Src)) return;    /* Apex Firewall (Milestone 38) */
    if (p[0] == 8) {                                       /* echo request: answer it */
        UCHAR r[1480];
        if (n > sizeof(r)) return;
        memcpy(r, p, n);
        r[0] = 0;
        PUT16(r + 2, 0);
        PUT16(r + 2, NetChecksum(r, n, 0));
        NetIpSend(Src, 1, r, n);
    } else if (p[0] == 0 && Ping.Waiting && Src == Ping.Ip && GET16(p + 4) == Ping.Id && GET16(p + 6) == Ping.Seq) {
        Ping.Answered = TRUE;
        Ping.Ttl = Ttl;
        Ping.Got = KeQueryTickCount();
        KeSetEvent(&Ping.Done, 0, FALSE);
    } else if (p[0] == 3 && n >= 28) {                     /* unreachable: tell TCP */
        NetTcpUnreachable(GET32(p + 8 + 16), p + 8 + 20, p[1]);
    }
}

NTSTATUS NetPing(ULONG Address, USHORT Sequence, ULONG TimeoutMs, PULONG RoundTripMs, PUCHAR Ttl)
{
    if (!NetCfg.Configured) return STATUS_NETWORK_UNREACHABLE;
    ExAcquireFastMutex(&NetLock);
    if (Ping.Waiting) { ExReleaseFastMutex(&NetLock); return STATUS_DEVICE_BUSY; }
    Ping.Waiting = TRUE;
    Ping.Answered = FALSE;
    Ping.Ip = Address;
    Ping.Id = 0x4150;
    Ping.Seq = Sequence;
    KeClearEvent(&Ping.Done);
    UCHAR p[40];
    p[0] = 8; p[1] = 0;
    PUT16(p + 2, 0);
    PUT16(p + 4, Ping.Id);
    PUT16(p + 6, Sequence);
    for (int i = 8; i < 40; i++) p[i] = (UCHAR)('a' + (i - 8) % 23);
    PUT16(p + 2, NetChecksum(p, 40, 0));
    Ping.Sent = KeQueryTickCount();
    NetIpSend(Address, 1, p, 40);
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    LARGE_INTEGER t = { .QuadPart = -(LONGLONG)TimeoutMs * 10000 };
    KeWaitForSingleObject(&Ping.Done, Executive, KernelMode, FALSE, &t);
    ExAcquireFastMutex(&NetLock);
    BOOLEAN ok = Ping.Answered;
    if (ok) { *RoundTripMs = (ULONG)(Ping.Got - Ping.Sent); *Ttl = Ping.Ttl; }
    Ping.Waiting = FALSE;
    ExReleaseFastMutex(&NetLock);
    return ok ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* ================================================================ UDP */
#define UDP_HANDLERS 12
static struct { USHORT Port; VOID (*Handler)(ULONG Src, USHORT SrcPort, PUCHAR Data, ULONG Length); } UdpPorts[UDP_HANDLERS];
/* px64's datagram sockets: a handler with a context each */
#define UDP_EX 128
static struct { USHORT Port; NET_UDP_HANDLER_EX Handler; PVOID Context; } UdpEx[UDP_EX];
static USHORT UdpNextPort = 50000;

static BOOLEAN UdpPortUsed(USHORT Port)
{
    if (Port == 68 || Port == 53053) return TRUE;
    for (int i = 0; i < UDP_HANDLERS; i++) if (UdpPorts[i].Port == Port) return TRUE;
    for (int i = 0; i < UDP_EX; i++) if (UdpEx[i].Port == Port) return TRUE;
    return FALSE;
}

NTSTATUS NetUdpBindEx(PUSHORT Port, BOOLEAN AskFirewall, NET_UDP_HANDLER_EX Handler, PVOID Context)
{
    ExAcquireFastMutex(&NetLock);
    USHORT p = *Port;
    if (!p) {
        for (int tries = 0; tries < 15000 && !p; tries++) {
            USHORT c = UdpNextPort;
            UdpNextPort = UdpNextPort >= 64999 ? 50000 : UdpNextPort + 1;
            if (!UdpPortUsed(c)) p = c;
        }
    } else if (UdpPortUsed(p)) { ExReleaseFastMutex(&NetLock); return STATUS_ADDRESS_ALREADY_EXISTS; }
    NTSTATUS st = STATUS_INSUFFICIENT_RESOURCES;
    for (int i = 0; p && i < UDP_EX; i++)
        if (!UdpEx[i].Port) { UdpEx[i].Handler = Handler; UdpEx[i].Context = Context; UdpEx[i].Port = p; st = STATUS_SUCCESS; break; }
    ExReleaseFastMutex(&NetLock);
    if (NT_SUCCESS(st)) { *Port = p; if (AskFirewall) NetFwListening(17, p); }
    return st;
}

NTSTATUS NetUdpSendEx(ULONG Dst, USHORT SrcPort, USHORT DstPort, PVOID Data, ULONG Length)
{
    ExAcquireFastMutex(&NetLock);
    NTSTATUS st = NetUdpSend(Dst, SrcPort, DstPort, Data, Length);
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    return st;
}

/* after it returns, the handler won't be called again (input is handled with NetLock held) */
VOID NetUdpUnbindEx(USHORT Port)
{
    ExAcquireFastMutex(&NetLock);
    for (int i = 0; i < UDP_EX; i++) if (UdpEx[i].Port == Port) { UdpEx[i].Port = 0; UdpEx[i].Handler = NULL; }
    ExReleaseFastMutex(&NetLock);
}

NTSTATUS NetUdpSend(ULONG Dst, USHORT SrcPort, USHORT DstPort, PVOID Data, ULONG Length)
{
    UCHAR p[1480];
    if (Length + 8 > sizeof(p)) return STATUS_INVALID_PARAMETER;
    PUT16(p, SrcPort);
    PUT16(p + 2, DstPort);
    PUT16(p + 4, (USHORT)(8 + Length));
    PUT16(p + 6, 0);
    memcpy(p + 8, Data, Length);
    USHORT c = NetChecksum(p, 8 + Length, NetPseudoSum(NetCfg.Address, Dst, 17, 8 + Length));
    PUT16(p + 6, c ? c : 0xFFFF);
    NetFwUdpSent(SrcPort);                                 /* its replies get through the firewall */
    return NetIpSend(Dst, 17, p, 8 + Length);
}

static VOID UdpBind(USHORT Port, VOID (*Handler)(ULONG, USHORT, PUCHAR, ULONG))
{
    for (int i = 0; i < UDP_HANDLERS; i++)
        if (!UdpPorts[i].Port || UdpPorts[i].Port == Port) { UdpPorts[i].Port = Port; UdpPorts[i].Handler = Handler; return; }
}

/* Milestone 32: for programs (Apex Chat finds people on the network with broadcasts) */
NTSTATUS NetUdpBind(USHORT Port, NET_UDP_HANDLER Handler)
{
    if (!Port || Port == 68 || Port == 53053) return STATUS_INVALID_PARAMETER;
    for (int i = 0; i < UDP_HANDLERS; i++)
        if (UdpPorts[i].Port == Port) {
            if (!Handler) { UdpPorts[i].Port = 0; UdpPorts[i].Handler = NULL; return STATUS_SUCCESS; }
            UdpPorts[i].Handler = Handler;
            return STATUS_SUCCESS;
        }
    if (!Handler) return STATUS_SUCCESS;
    for (int i = 0; i < UDP_HANDLERS; i++)
        if (!UdpPorts[i].Port) { UdpPorts[i].Handler = Handler; UdpPorts[i].Port = Port; NetFwListening(17, Port); return STATUS_SUCCESS; }
    return STATUS_INSUFFICIENT_RESOURCES;
}
ULONG NetBroadcastAddress(VOID)
{
    if (!NetCfg.Address) return 0xFFFFFFFF;
    return NetCfg.Address | ~NetCfg.Mask;
}

VOID NetUdpInput(ULONG Src, ULONG Dst, PUCHAR p, ULONG n)
{
    UNREFERENCED_PARAMETER(Dst);
    if (n < 8) return;
    ULONG len = GET16(p + 4);
    if (len < 8 || len > n) return;
    USHORT dport = GET16(p + 2);
    if (!NetFwAllowUdp(Src, dport)) return;
    for (int i = 0; i < UDP_HANDLERS; i++)
        if (UdpPorts[i].Port == dport) { UdpPorts[i].Handler(Src, GET16(p), p + 8, len - 8); return; }
    for (int i = 0; i < UDP_EX; i++)
        if (UdpEx[i].Port == dport && UdpEx[i].Handler) { UdpEx[i].Handler(UdpEx[i].Context, Src, GET16(p), p + 8, len - 8); return; }
}

/* ================================================================ DHCP */
enum { DHCP_IDLE, DHCP_DISCOVER, DHCP_REQUEST, DHCP_BOUND };
static struct { int State; ULONG Xid, Offered, Server; ULONGLONG Next; ULONG Tries; ULONGLONG RenewAt; } Dhcp;

static VOID DhcpSend(UCHAR Type)
{
    UCHAR p[300];
    memset(p, 0, sizeof(p));
    p[0] = 1; p[1] = 1; p[2] = 6;
    PUT32(p + 4, Dhcp.Xid);
    if (Dhcp.State == DHCP_BOUND) PUT32(p + 12, NetCfg.Address);      /* renewing */
    else PUT16(p + 10, 0x8000);                                      /* answer by broadcast */
    memcpy(p + 28, NetAdapter->Mac, 6);
    PUT32(p + 236, 0x63825363);
    ULONG o = 240;
    p[o++] = 53; p[o++] = 1; p[o++] = Type;
    p[o++] = 61; p[o++] = 7; p[o++] = 1; memcpy(p + o, NetAdapter->Mac, 6); o += 6;
    if (Type == 3 && Dhcp.State != DHCP_BOUND) {
        p[o++] = 50; p[o++] = 4; PUT32(p + o, Dhcp.Offered); o += 4;
        p[o++] = 54; p[o++] = 4; PUT32(p + o, Dhcp.Server); o += 4;
    }
    static const char host[] = "APEXOS-PC";
    p[o++] = 12; p[o++] = sizeof(host) - 1; memcpy(p + o, host, sizeof(host) - 1); o += sizeof(host) - 1;
    p[o++] = 55; p[o++] = 4; p[o++] = 1; p[o++] = 3; p[o++] = 6; p[o++] = 51;
    p[o++] = 255;
    ULONG dst = Dhcp.State == DHCP_BOUND ? Dhcp.Server : 0xFFFFFFFF;
    if (dst == 0xFFFFFFFF) {
        /* from 0.0.0.0 to everyone */
        ULONG saved = NetCfg.Address;
        if (Dhcp.State != DHCP_BOUND) NetCfg.Address = 0;
        NetUdpSend(dst, 68, 67, p, MAX(o, 300u));
        NetCfg.Address = saved;
    } else NetUdpSend(dst, 68, 67, p, MAX(o, 300u));
}

static VOID DhcpStart(VOID)
{
    Dhcp.State = DHCP_DISCOVER;
    Dhcp.Xid = NetRandom();
    Dhcp.Tries = 0;
    Dhcp.Next = 0;
}

static VOID DhcpInput(ULONG Src, USHORT SrcPort, PUCHAR p, ULONG n)
{
    UNREFERENCED_PARAMETER(Src); UNREFERENCED_PARAMETER(SrcPort);
    if (n < 240 || p[0] != 2 || GET32(p + 4) != Dhcp.Xid || GET32(p + 236) != 0x63825363) return;
    if (memcmp(p + 28, NetAdapter->Mac, 6)) return;
    UCHAR type = 0;
    ULONG mask = 0, router = 0, dns[2] = { 0, 0 }, lease = 0, server = 0;
    for (ULONG o = 240; o < n && p[o] != 255;) {
        UCHAR code = p[o];
        if (code == 0) { o++; continue; }
        if (o + 1 >= n) break;
        UCHAR len = p[o + 1];
        PUCHAR v = p + o + 2;
        if (o + 2 + len > n) break;
        switch (code) {
        case 53: if (len >= 1) type = v[0]; break;
        case 1: if (len >= 4) mask = GET32(v); break;
        case 3: if (len >= 4) router = GET32(v); break;
        case 6: if (len >= 4) dns[0] = GET32(v); if (len >= 8) dns[1] = GET32(v + 4); break;
        case 51: if (len >= 4) lease = GET32(v); break;
        case 54: if (len >= 4) server = GET32(v); break;
        }
        o += 2 + len;
    }
    ULONG yiaddr = GET32(p + 16);
    if (type == 2 && Dhcp.State == DHCP_DISCOVER) {          /* offer */
        Dhcp.Offered = yiaddr;
        Dhcp.Server = server;
        Dhcp.State = DHCP_REQUEST;
        Dhcp.Tries = 0;
        DhcpSend(3);
        Dhcp.Next = KeQueryTickCount() + 3000;
    } else if (type == 5 && (Dhcp.State == DHCP_REQUEST || Dhcp.State == DHCP_BOUND)) {   /* ack */
        BOOLEAN changed = NetCfg.Address != yiaddr;
        NetCfg.Address = yiaddr;
        NetCfg.Mask = mask ? mask : 0xFFFFFF00;
        NetCfg.Gateway = router;
        NetCfg.Dns[0] = dns[0];
        NetCfg.Dns[1] = dns[1];
        NetCfg.DhcpServer = server ? server : Dhcp.Server;
        NetCfg.LeaseSeconds = lease ? lease : 86400;
        NetCfg.LeaseObtained = KeQueryTickCount();
        NetCfg.Configured = TRUE;
        Dhcp.Server = NetCfg.DhcpServer;
        Dhcp.State = DHCP_BOUND;
        Dhcp.RenewAt = KeQueryTickCount() + (ULONGLONG)MIN(NetCfg.LeaseSeconds, 0x7FFFFFFFu / 1000) * 500;
        NetGeneration++;
        if (changed) {
            CHAR a[16], m[16], g[16], d[16];
            NetFormatAddress(yiaddr, a); NetFormatAddress(NetCfg.Mask, m);
            NetFormatAddress(router, g); NetFormatAddress(dns[0], d);
            DbgPrint("Net: DHCP: address %s mask %s gateway %s DNS %s, lease %u s\n", a, m, g, d, NetCfg.LeaseSeconds);
        }
    } else if (type == 6) {                                   /* nak: start over */
        NetCfg.Configured = FALSE;
        NetCfg.Address = 0;
        NetGeneration++;
        DhcpStart();
    }
}

static VOID DhcpTimer(VOID)
{
    ULONGLONG now = KeQueryTickCount();
    switch (Dhcp.State) {
    case DHCP_DISCOVER:
    case DHCP_REQUEST:
        if (now < Dhcp.Next) return;
        if (Dhcp.State == DHCP_REQUEST && ++Dhcp.Tries > 3) { DhcpStart(); return; }
        if (Dhcp.State == DHCP_DISCOVER) Dhcp.Tries++;
        DhcpSend(Dhcp.State == DHCP_DISCOVER ? 1 : 3);
        Dhcp.Next = now + MIN(2000u << MIN(Dhcp.Tries, 4u), 30000u);
        break;
    case DHCP_BOUND:
        if (now >= Dhcp.RenewAt) {
            Dhcp.Xid = NetRandom();
            DhcpSend(3);
            Dhcp.RenewAt = now + 60000;
        }
        break;
    }
}

NTSTATUS NetRenew(VOID)
{
    if (!NetAdapter) return STATUS_NETWORK_UNREACHABLE;
    ExAcquireFastMutex(&NetLock);
    NetCfg.Configured = FALSE;
    NetCfg.Address = 0;
    NetGeneration++;
    DhcpStart();
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    for (int i = 0; i < 100 && !NetCfg.Configured; i++) KeSleepMs(100);
    return NetCfg.Configured ? STATUS_SUCCESS : STATUS_IO_TIMEOUT;
}

/* ================================================================ DNS */
#define DNS_CACHE 32
static struct { CHAR Name[128]; ULONG Ip; ULONGLONG Expires; } DnsCache[DNS_CACHE];
static struct { BOOLEAN Waiting; USHORT Id; ULONG Ip; BOOLEAN Failed; KEVENT Done; } DnsQuery;
static KEVENT DnsTurn;                 /* one question at a time */

static BOOLEAN DnsSkipName(PUCHAR p, ULONG n, ULONG *o)
{
    while (*o < n) {
        UCHAR l = p[*o];
        if (l == 0) { (*o)++; return TRUE; }
        if ((l & 0xC0) == 0xC0) { *o += 2; return TRUE; }
        *o += 1 + l;
    }
    return FALSE;
}

static VOID DnsInput(ULONG Src, USHORT SrcPort, PUCHAR p, ULONG n)
{
    UNREFERENCED_PARAMETER(Src); UNREFERENCED_PARAMETER(SrcPort);
    if (!DnsQuery.Waiting || n < 12 || GET16(p) != DnsQuery.Id || !(p[2] & 0x80)) return;
    ULONG qd = GET16(p + 4), an = GET16(p + 6), o = 12;
    if ((p[3] & 15) != 0) { DnsQuery.Failed = TRUE; KeSetEvent(&DnsQuery.Done, 0, FALSE); return; }
    for (ULONG i = 0; i < qd; i++) { if (!DnsSkipName(p, n, &o)) return; o += 4; }
    for (ULONG i = 0; i < an && o < n; i++) {
        if (!DnsSkipName(p, n, &o) || o + 10 > n) break;
        USHORT type = GET16(p + o), cls = GET16(p + o + 2), rdlen = GET16(p + o + 8);
        o += 10;
        if (type == 1 && cls == 1 && rdlen == 4 && o + 4 <= n) {
            DnsQuery.Ip = GET32(p + o);
            KeSetEvent(&DnsQuery.Done, 0, FALSE);
            return;
        }
        o += rdlen;                                          /* CNAMEs come before the A record */
    }
    DnsQuery.Failed = TRUE;
    KeSetEvent(&DnsQuery.Done, 0, FALSE);
}

NTSTATUS NetResolve(PCSTR Host, PULONG Address, ULONG TimeoutMs)
{
    if (NetParseAddress(Host, Address)) return STATUS_SUCCESS;
    if (!_stricmp(Host, "localhost")) { *Address = 0x7F000001; return STATUS_SUCCESS; }
    SIZE_T len = strlen(Host);
    if (!len || len >= 127) return STATUS_BAD_NETWORK_NAME;
    if (!NetCfg.Configured) return STATUS_NETWORK_UNREACHABLE;
    ULONGLONG now = KeQueryTickCount();
    ExAcquireFastMutex(&NetLock);
    for (int i = 0; i < DNS_CACHE; i++)
        if (DnsCache[i].Name[0] && !_stricmp(DnsCache[i].Name, Host) && DnsCache[i].Expires > now) {
            *Address = DnsCache[i].Ip;
            ExReleaseFastMutex(&NetLock);
            return STATUS_SUCCESS;
        }
    ExReleaseFastMutex(&NetLock);

    LARGE_INTEGER turn = { .QuadPart = -(LONGLONG)TimeoutMs * 10000 };
    if (KeWaitForSingleObject(&DnsTurn, Executive, KernelMode, FALSE, &turn) != STATUS_SUCCESS) return STATUS_IO_TIMEOUT;
    NTSTATUS result = STATUS_BAD_NETWORK_NAME;
    for (int attempt = 0; attempt < 4; attempt++) {
        ULONG server = NetCfg.Dns[attempt & 1] ? NetCfg.Dns[attempt & 1] : NetCfg.Dns[0];
        if (!server) server = NetCfg.Gateway;
        if (!server) { result = STATUS_NETWORK_UNREACHABLE; break; }
        UCHAR q[300];
        USHORT id = (USHORT)NetRandom();
        PUT16(q, id); PUT16(q + 2, 0x0100); PUT16(q + 4, 1); PUT16(q + 6, 0); PUT16(q + 8, 0); PUT16(q + 10, 0);
        ULONG o = 12;
        for (PCSTR s = Host; *s;) {
            PCSTR dot = strchr(s, '.');
            ULONG l = dot ? (ULONG)(dot - s) : (ULONG)strlen(s);
            if (l == 0 || l > 63) { result = STATUS_BAD_NETWORK_NAME; goto done; }
            q[o++] = (UCHAR)l;
            memcpy(q + o, s, l);
            o += l;
            s += l;
            if (*s == '.') s++;
        }
        q[o++] = 0;
        PUT16(q + o, 1); PUT16(q + o + 2, 1); o += 4;
        ExAcquireFastMutex(&NetLock);
        DnsQuery.Waiting = TRUE;
        DnsQuery.Failed = FALSE;
        DnsQuery.Id = id;
        DnsQuery.Ip = 0;
        KeClearEvent(&DnsQuery.Done);
        NetUdpSend(server, 53053, 53, q, o);
        ExReleaseFastMutex(&NetLock);
        NetSignal();
        LARGE_INTEGER t = { .QuadPart = -(LONGLONG)MIN(TimeoutMs / 2 + 500, 3000u) * 10000 };
        KeWaitForSingleObject(&DnsQuery.Done, Executive, KernelMode, FALSE, &t);
        ExAcquireFastMutex(&NetLock);
        DnsQuery.Waiting = FALSE;
        ULONG ip = DnsQuery.Ip;
        BOOLEAN failed = DnsQuery.Failed;
        if (ip) {
            int slot = 0;
            for (int i = 0; i < DNS_CACHE; i++) if (DnsCache[i].Expires < DnsCache[slot].Expires) slot = i;
            strcpy(DnsCache[slot].Name, Host);
            DnsCache[slot].Ip = ip;
            DnsCache[slot].Expires = KeQueryTickCount() + 300000;
        }
        ExReleaseFastMutex(&NetLock);
        if (ip) { *Address = ip; result = STATUS_SUCCESS; break; }
        if (failed) { result = STATUS_BAD_NETWORK_NAME; break; }
        result = STATUS_IO_TIMEOUT;
    }
done:
    KeSetEvent(&DnsTurn, 0, FALSE);
    return result;
}

/* ================================================================ receiving */
VOID NetIndicateReceive(PNET_ADAPTER Adapter, PVOID Frame, ULONG Length)
{
    PUCHAR f = Frame;
    if (Length < 14) return;
    Adapter->RxPackets++;
    Adapter->RxBytes += Length;
    USHORT type = GET16(f + 12);
    if (type == 0x0806) ArpInput(f + 14, Length - 14);
    else if (type == 0x888E) WlanEapolFromNet(f, Length);        /* 802.1X: Wi-Fi's key handshake */
    else if (type == 0x0800) {
        /* learn the sender's MAC from IP packets too: saves ARP round trips */
        IpInput(f + 14, Length - 14);
    }
}

/*
 * Wi-Fi (Milestone 27). The stack has one interface at a time. When a Wi-Fi network is joined and
 * the cable has no working address, Wi-Fi takes over: its adapter becomes the interface and asks
 * DHCP for an address. When Wi-Fi leaves, the wired adapter is back.
 */
static BOOLEAN NetRestart;              /* ask DHCP again on the new interface */

/* called by wlan.c from wherever the state changed (sometimes from inside the receive path, with
   NetLock held), so it only leaves a note: NetThread does the switch */
static PNET_ADAPTER volatile WifiPending;
static volatile LONG WifiPendingUp = -1;

VOID NetSetWireless(PVOID WifiAdapter, BOOLEAN Connected)
{
    if (!WifiAdapter) return;
    WifiPending = WifiAdapter;
    WifiPendingUp = Connected;
    NetSignal();
}

static VOID ApplyWireless(VOID)       /* NetLock held */
{
    LONG up = WifiPendingUp;
    PNET_ADAPTER w = WifiPending;
    if (up < 0 || !w) return;
    WifiPendingUp = -1;
    if (up && NetAdapter != w) {
        if (NetAdapter && NetAdapter->LinkUp && NetCfg.Configured) {
            DbgPrint("Net: Wi-Fi joined; the cable already has an address, so it keeps the traffic\n");
            return;
        }
        NetWired = NetAdapter;
        NetAdapter = w;
        w->LinkUp = TRUE;
        NetCfg.Wireless = TRUE;
        DbgPrint("Net: traffic moves to Wi-Fi (%s)\n", w->Name);
    } else if (!up && NetAdapter == w) {
        w->LinkUp = FALSE;
        NetAdapter = NetWired;
        NetWired = NULL;
        NetCfg.Wireless = FALSE;
        DbgPrint("Net: Wi-Fi left; traffic back on %s\n", NetAdapter ? NetAdapter->Name : "no adapter");
    } else return;
    NetCfg.Configured = FALSE;
    NetCfg.Address = NetCfg.Gateway = 0;
    memset(Arp, 0, sizeof(Arp));
    Dhcp.State = DHCP_IDLE;
    NetRestart = TRUE;
    NetGeneration++;
}

static VOID NetThread(PVOID Context)
{
    UNREFERENCED_PARAMETER(Context);
    BOOLEAN wasUp = FALSE;
    for (;;) {
        LARGE_INTEGER t = { .QuadPart = -2 * 10000 };      /* 2 ms: polled adapters and the timers */
        KeWaitForSingleObject(&NetWake, Executive, KernelMode, FALSE, &t);
        ExAcquireFastMutex(&NetLock);
        LoopDeliver();
        ApplyWireless();
        if (!NetAdapter) NetTcpTimer();
        if (NetAdapter) {
            if (NetAdapter->Poll) NetAdapter->Poll(NetAdapter);
            if (NetRestart) { NetRestart = FALSE; wasUp = !NetAdapter->LinkUp; }   /* a new interface: as if its cable just changed */
            if (NetWired && NetWired->Poll) NetWired->Poll(NetWired);
            if (NetAdapter->LinkUp != wasUp) {
                wasUp = NetAdapter->LinkUp;
                NetCfg.LinkUp = wasUp;
                NetGeneration++;
                DbgPrint("Net: cable %s\n", wasUp ? "connected" : "unplugged");
                if (wasUp) DhcpStart();
                else { NetCfg.Configured = FALSE; NetCfg.Address = 0; Dhcp.State = DHCP_IDLE; }
            }
            if (wasUp) DhcpTimer();
            NetTcpTimer();
        }
        ExReleaseFastMutex(&NetLock);
    }
}

/* ================================================================ start */
NTSTATUS TcpipDriverEntry(PDRIVER_OBJECT Drv, PUNICODE_STRING Reg)
{
    UNREFERENCED_PARAMETER(Drv); UNREFERENCED_PARAMETER(Reg);
    ExInitializeFastMutex(&NetLock);
    KeInitializeEvent(&NetWake, SynchronizationEvent, FALSE);
    KeInitializeEvent(&Ping.Done, NotificationEvent, FALSE);
    KeInitializeEvent(&DnsQuery.Done, NotificationEvent, FALSE);
    KeInitializeEvent(&DnsTurn, SynchronizationEvent, TRUE);
    NetSeed = (ULONG)KeQueryTickCount() ^ 0x5A17C0DE;
    NetTcpInitialize();
    UdpBind(68, DhcpInput);
    UdpBind(53053, DnsInput);

    /* the network adapters: VirtualBox's PCnet-FAST III and Intel PRO/1000, and NE2000 (QEMU, v86);
       on real PCs (Milestone 35) Intel's PRO/1000, I219, I225/I226 and I210/I211, and Realtek's
       RTL8111/8168 and RTL8125 */
    static PCI_DEVICE_INFO pci[64];
    ULONG n = HalPciEnumerate(pci, 64);
    for (ULONG i = 0; i < n && !NetAdapter; i++) {
        PPCI_DEVICE_INFO d = &pci[i];
        if (d->ClassCode != 0x02) continue;
        if (d->VendorId == 0x1022 && (d->DeviceId == 0x2000 || d->DeviceId == 0x2001)) PcnetStart(d);
        else if (d->VendorId == 0x8086 && E1000Supports(d->DeviceId)) E1000Start(d);
        else if (d->VendorId == 0x8086 && IgbSupports(d->DeviceId)) IgbStart(d);
        else if (RtlSupports(d->VendorId, d->DeviceId)) RtlStart(d);
        else if (d->VendorId == 0x10EC && d->DeviceId == 0x8029) Ne2kStart(d);
        else DbgPrint("Net: network adapter %04x:%04x isn't supported\n", d->VendorId, d->DeviceId);
    }
    WlanInitialize();                                     /* Wi-Fi (Milestone 25): /WLANSIM's adapter, Intel cards */
    if (!NetAdapter) {
        /* no network, but programs on this computer can still talk to each other (127.0.0.1) */
        DbgPrint("Net: no network adapter (loopback only)\n");
        return PsCreateSystemThread(NULL, NetThread, NULL, 14, "Tcpip");
    }
    NetStarted = TRUE;
    return PsCreateSystemThread(NULL, NetThread, NULL, 14, "Tcpip");
}
