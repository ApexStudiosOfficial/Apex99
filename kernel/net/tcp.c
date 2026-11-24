/*
 * tcp.c - TCP: outgoing connections (what a browser needs), with
 * retransmission, flow control and an orderly close.
 *
 * Kept simple on purpose: segments that arrive out of order are dropped
 * (the sender sends them again), every segment is acknowledged at once,
 * and there's no congestion control beyond the retransmission back-off.
 */
#include "netp.h"

#define BUF_SIZE     65536
#define OUR_MSS      1460
#define RTO_MIN      300
#define RTO_MAX      30000
#define MAX_RETRIES  8

enum { TCP_CLOSED, TCP_SYN_SENT, TCP_SYN_RCVD, TCP_ESTABLISHED, TCP_FIN_WAIT_1, TCP_FIN_WAIT_2, TCP_CLOSE_WAIT,
       TCP_LAST_ACK, TCP_TIME_WAIT };

#define F_FIN 0x01
#define F_SYN 0x02
#define F_RST 0x04
#define F_PSH 0x08
#define F_ACK 0x10

typedef struct _NET_SOCKET {
    LIST_ENTRY Link;
    int State;
    ULONG RemoteIp;
    USHORT LocalPort, RemotePort;
    ULONG Iss, SndUna, SndNxt, SndWnd;
    ULONG RcvNxt;
    USHORT PeerMss;
    PUCHAR SndBuf, RcvBuf;
    ULONG RcvCap;                    /* grows past BUF_SIZE for senders that ignore our window */
    ULONG SndHead, SndLen;           /* bytes from SndUna on: sent but unacked, then unsent */
    ULONG RcvHead, RcvLen;
    ULONG AdvertisedWindow;
    BOOLEAN FinQueued, FinSent, PeerFin, AppClosed;
    NTSTATUS Error;
    ULONG Rto, Retries;
    ULONGLONG RtoAt, SentAt, Deadline;
    BOOLEAN Timing;
    ULONG TimingSeq;
    LONG Srtt;
    KEVENT Event;                    /* something changed: data, room, state */
    struct _NET_LISTENER *Listener;  /* a connection coming in, until it's accepted */
    NET_TCP_NOTIFY Notify;           /* called (NetLock held) whenever Event is set */
    PVOID NotifyContext;
} NET_SOCKET;

/* a port that takes connections: the ones that finished the handshake wait in a queue */
#define ACCEPT_QUEUE 16
typedef struct _NET_LISTENER {
    LIST_ENTRY Link;
    USHORT Port;
    NET_SOCKET *Queue[ACCEPT_QUEUE];
    ULONG Count;
    BOOLEAN Closed;
    KEVENT Event;
    NET_TCP_NOTIFY Notify;
    PVOID NotifyContext;
} NET_LISTENER;
static LIST_ENTRY Listeners;

static LIST_ENTRY Sockets;
BOOLEAN NetTrace;
static USHORT NextPort;

static ULONG Free(NET_SOCKET *s) { return s->RcvLen >= BUF_SIZE ? 0 : BUF_SIZE - s->RcvLen; }

/* something changed on the socket: waiters wake, and whoever asked is told (px64's sockets) */
static VOID Signal(NET_SOCKET *s)
{
    KeSetEvent(&s->Event, 0, FALSE);
    if (s->Notify) s->Notify(s->NotifyContext);
}

static VOID SignalListener(struct _NET_LISTENER *l);

/* some peers (and v86's NAT) send past the window and never retransmit: keep what they send */
static VOID GrowReceive(NET_SOCKET *s, ULONG Need)
{
    if (Need <= s->RcvCap || Need > (8u << 20)) return;
    ULONG cap = s->RcvCap;
    while (cap < Need) cap *= 2;
    PUCHAR n = ExAllocatePoolWithTag(NonPagedPool, cap, 'pcTN');
    if (!n) return;
    for (ULONG i = 0; i < s->RcvLen; i++) n[i] = s->RcvBuf[(s->RcvHead + i) % s->RcvCap];
    ExFreePool(s->RcvBuf);
    s->RcvBuf = n;
    s->RcvHead = 0;
    s->RcvCap = cap;
}

static NET_SOCKET *NewSocket(VOID)
{
    NET_SOCKET *s = ExAllocatePoolZero(NonPagedPool, sizeof(NET_SOCKET), 'pcTN');
    if (!s) return NULL;
    s->SndBuf = ExAllocatePoolWithTag(NonPagedPool, BUF_SIZE, 'pcTN');
    s->RcvBuf = ExAllocatePoolWithTag(NonPagedPool, BUF_SIZE, 'pcTN');
    s->RcvCap = BUF_SIZE;
    if (!s->SndBuf || !s->RcvBuf) {
        if (s->SndBuf) ExFreePool(s->SndBuf);
        if (s->RcvBuf) ExFreePool(s->RcvBuf);
        ExFreePool(s);
        return NULL;
    }
    KeInitializeEvent(&s->Event, NotificationEvent, FALSE);
    return s;
}

/* ------------------------------------------------------------ sending segments */
static VOID Segment(NET_SOCKET *s, ULONG Seq, UCHAR Flags, const UCHAR *Data, ULONG Length)
{
    UCHAR p[24 + OUR_MSS];
    ULONG hl = (Flags & F_SYN) ? 24 : 20;
    PUT16(p, s->LocalPort);
    PUT16(p + 2, s->RemotePort);
    PUT32(p + 4, Seq);
    PUT32(p + 8, (Flags & F_ACK) ? s->RcvNxt : 0);
    p[12] = (UCHAR)((hl / 4) << 4);
    p[13] = Flags;
    ULONG win = MIN(Free(s), 65535u);
    s->AdvertisedWindow = win;
    PUT16(p + 14, win);
    PUT16(p + 16, 0);
    PUT16(p + 18, 0);
    if (hl == 24) { p[20] = 2; p[21] = 4; PUT16(p + 22, OUR_MSS); }
    if (Length) memcpy(p + hl, Data, Length);
    PUT16(p + 16, NetChecksum(p, hl + Length, NetPseudoSum(NetSourceFor(s->RemoteIp), s->RemoteIp, 6, hl + Length)));
    NetIpSend(s->RemoteIp, 6, p, hl + Length);
}

static VOID SendAck(NET_SOCKET *s) { Segment(s, s->SndNxt, F_ACK, NULL, 0); }

static VOID Reset(ULONG Ip, USHORT LocalPort, USHORT RemotePort, ULONG Seq, ULONG Ack, BOOLEAN WithAck)
{
    NET_SOCKET t;
    memset(&t, 0, sizeof(t));
    t.RemoteIp = Ip;
    t.LocalPort = LocalPort;
    t.RemotePort = RemotePort;
    t.RcvNxt = Ack;
    t.RcvLen = BUF_SIZE;                     /* window 0 */
    Segment(&t, Seq, F_RST | (WithAck ? F_ACK : 0), NULL, 0);
}

static VOID ArmTimer(NET_SOCKET *s)
{
    s->RtoAt = KeQueryTickCount() + s->Rto;
}

/* send what the window allows */
static VOID Output(NET_SOCKET *s)
{
    if (s->State != TCP_ESTABLISHED && s->State != TCP_CLOSE_WAIT && s->State != TCP_FIN_WAIT_1 &&
        s->State != TCP_LAST_ACK)
        return;
    ULONG mss = MIN((ULONG)s->PeerMss, (ULONG)OUR_MSS);
    for (;;) {
        ULONG inFlight = s->SndNxt - s->SndUna - (s->FinSent ? 1 : 0);
        ULONG unsent = s->SndLen - inFlight;
        ULONG wnd = s->SndWnd;
        ULONG room = wnd > inFlight ? wnd - inFlight : 0;
        ULONG n = MIN(MIN(unsent, room), mss);
        if (!n) break;
        UCHAR chunk[OUR_MSS];
        ULONG at = (s->SndHead + inFlight) % BUF_SIZE;
        for (ULONG i = 0; i < n; i++) chunk[i] = s->SndBuf[(at + i) % BUF_SIZE];
        if (!s->Timing) { s->Timing = TRUE; s->TimingSeq = s->SndNxt + n; s->SentAt = KeQueryTickCount(); }
        Segment(s, s->SndNxt, F_ACK | F_PSH, chunk, n);
        s->SndNxt += n;
        if (!s->RtoAt) ArmTimer(s);
    }
    /* the FIN goes after the last byte */
    ULONG inFlight = s->SndNxt - s->SndUna - (s->FinSent ? 1 : 0);
    if (s->FinQueued && !s->FinSent && inFlight == s->SndLen) {
        Segment(s, s->SndNxt, F_ACK | F_FIN, NULL, 0);
        s->SndNxt++;
        s->FinSent = TRUE;
        if (s->State == TCP_ESTABLISHED) s->State = TCP_FIN_WAIT_1;
        else if (s->State == TCP_CLOSE_WAIT) s->State = TCP_LAST_ACK;
        if (!s->RtoAt) ArmTimer(s);
    }
}

static VOID Fail(NET_SOCKET *s, NTSTATUS Error)
{
    if (!s->Error) s->Error = Error;
    s->State = TCP_CLOSED;
    s->RtoAt = 0;
    Signal(s);
}

/* ------------------------------------------------------------ receiving segments */
static BOOLEAN SeqBetween(ULONG a, ULONG b, ULONG c) { return (LONG)(b - a) > 0 && (LONG)(c - b) >= 0; }  /* a < b <= c */

VOID NetTcpInput(ULONG Src, ULONG Dst, PUCHAR p, ULONG n)
{
    if (n < 20) return;
    ULONG hl = (p[12] >> 4) * 4;
    if (hl < 20 || hl > n) return;
    if (NetChecksum(p, n, NetPseudoSum(Src, Dst, 6, n)) != 0) return;
    USHORT sport = GET16(p), dport = GET16(p + 2);
    ULONG seq = GET32(p + 4), ack = GET32(p + 8);
    UCHAR flags = p[13];
    ULONG wnd = GET16(p + 14);
    PUCHAR data = p + hl;
    ULONG len = n - hl;
    if (len && NetTrace) DbgPrint("tcp: [%u] in seq %u len %u\n", (ULONG)KeQueryTickCount(), seq, len);

    NET_SOCKET *s = NULL;
    for (PLIST_ENTRY e = Sockets.Flink; e != &Sockets; e = e->Flink) {
        NET_SOCKET *x = CONTAINING_RECORD(e, NET_SOCKET, Link);
        if (x->State != TCP_CLOSED && x->RemoteIp == Src && x->RemotePort == sport && x->LocalPort == dport) { s = x; break; }
    }
    if (!s && (flags & F_SYN) && !(flags & (F_ACK | F_RST)) && !NetFwAllowTcp(Src, dport)) return;   /* Apex Firewall: dropped, no reset */
    if (!s && (flags & F_SYN) && !(flags & (F_ACK | F_RST))) {
        /* a connection to a port someone listens on: SYN+ACK, and it waits for the ACK */
        for (PLIST_ENTRY e = Listeners.Flink; e != &Listeners; e = e->Flink) {
            NET_LISTENER *l = CONTAINING_RECORD(e, NET_LISTENER, Link);
            if (l->Closed || l->Port != dport || l->Count >= ACCEPT_QUEUE) continue;
            s = NewSocket();
            if (!s) break;
            s->Listener = l;
            s->AppClosed = TRUE;                 /* nobody owns it until it's accepted */
            s->Deadline = KeQueryTickCount() + 20000;
            s->RemoteIp = Src;
            s->RemotePort = sport;
            s->LocalPort = dport;
            s->Iss = NetRandom();
            s->SndUna = s->Iss;
            s->SndNxt = s->Iss + 1;
            s->RcvNxt = seq + 1;
            s->SndWnd = wnd;
            s->PeerMss = 536;
            for (ULONG o = 20; o + 1 < hl;) {
                UCHAR kind = p[o];
                if (kind == 0) break;
                if (kind == 1) { o++; continue; }
                UCHAR olen = p[o + 1];
                if (olen < 2 || o + olen > hl) break;
                if (kind == 2 && olen == 4) s->PeerMss = GET16(p + o + 2);
                o += olen;
            }
            s->Rto = 1000;
            s->State = TCP_SYN_RCVD;
            InsertTailList(&Sockets, &s->Link);
            Segment(s, s->Iss, F_SYN | F_ACK, NULL, 0);
            ArmTimer(s);
            return;
        }
    }
    if (!s) {
        if (!(flags & F_RST))
            Reset(Src, dport, sport, (flags & F_ACK) ? ack : 0, seq + len + ((flags & F_SYN) ? 1 : 0), !(flags & F_ACK));
        return;
    }

    if (s->State == TCP_SYN_RCVD) {
        if (flags & F_RST) { s->State = TCP_CLOSED; return; }
        if (flags & F_SYN) { Segment(s, s->Iss, F_SYN | F_ACK, NULL, 0); return; }   /* our SYN+ACK got lost */
        if (!(flags & F_ACK) || ack != s->Iss + 1) return;
        NET_LISTENER *l = s->Listener;
        if (!l || l->Closed || l->Count >= ACCEPT_QUEUE) {
            Reset(Src, dport, sport, ack, 0, FALSE);
            s->State = TCP_CLOSED;
            return;
        }
        s->SndUna = ack;
        s->SndWnd = wnd;
        s->RtoAt = 0;
        s->Retries = 0;
        s->State = TCP_ESTABLISHED;
        s->AppClosed = FALSE;
        s->Deadline = 0;
        l->Queue[l->Count++] = s;
        SignalListener(l);
        /* data may come with the ACK: go on as an open connection */
    }

    if (s->State == TCP_SYN_SENT) {
        if ((flags & F_ACK) && ack != s->Iss + 1) {
            if (!(flags & F_RST)) Reset(Src, dport, sport, ack, 0, FALSE);
            return;
        }
        if (flags & F_RST) { if (flags & F_ACK) Fail(s, STATUS_CONNECTION_REFUSED); return; }
        if (!(flags & F_SYN) || !(flags & F_ACK)) return;
        s->RcvNxt = seq + 1;
        s->SndUna = ack;
        s->SndWnd = wnd;
        s->PeerMss = 536;
        for (ULONG o = 20; o + 1 < hl;) {
            UCHAR kind = p[o];
            if (kind == 0) break;
            if (kind == 1) { o++; continue; }
            UCHAR olen = p[o + 1];
            if (olen < 2 || o + olen > hl) break;
            if (kind == 2 && olen == 4) s->PeerMss = GET16(p + o + 2);
            o += olen;
        }
        if (s->Timing) { s->Srtt = (LONG)(KeQueryTickCount() - s->SentAt); s->Timing = FALSE; }
        s->Rto = MAX((ULONG)RTO_MIN, (ULONG)s->Srtt * 3);
        s->RtoAt = 0;
        s->Retries = 0;
        s->State = TCP_ESTABLISHED;
        SendAck(s);
        Signal(s);
        Output(s);
        return;
    }

    if (flags & F_RST) {
        /* only a reset inside the window counts */
        if (seq == s->RcvNxt || (LONG)(seq - s->RcvNxt) >= 0) Fail(s, STATUS_CONNECTION_RESET);
        return;
    }
    if (flags & F_SYN) { SendAck(s); return; }                 /* a repeated SYN+ACK: our ACK got lost */

    if (flags & F_ACK) {
        if (SeqBetween(s->SndUna, ack, s->SndNxt)) {
            ULONG acked = ack - s->SndUna;
            if (s->FinSent && ack == s->SndNxt) acked--;          /* the FIN takes a sequence number */
            acked = MIN(acked, s->SndLen);
            s->SndHead = (s->SndHead + acked) % BUF_SIZE;
            s->SndLen -= acked;
            s->SndUna = ack;
            s->Retries = 0;
            if (s->Timing && (LONG)(ack - s->TimingSeq) >= 0) {
                LONG rtt = (LONG)(KeQueryTickCount() - s->SentAt);
                s->Srtt = s->Srtt ? (s->Srtt * 7 + rtt) / 8 : rtt;
                s->Timing = FALSE;
            }
            s->Rto = (ULONG)MIN(MAX((LONG)RTO_MIN, s->Srtt * 3), (LONG)RTO_MAX);
            s->RtoAt = s->SndUna == s->SndNxt ? 0 : KeQueryTickCount() + s->Rto;
            Signal(s);
            if (s->FinSent && ack == s->SndNxt) {
                if (s->State == TCP_FIN_WAIT_1) s->State = TCP_FIN_WAIT_2;
                else if (s->State == TCP_LAST_ACK) { s->State = TCP_CLOSED; Signal(s); return; }
            }
        }
        if ((LONG)(ack - s->SndUna) >= 0) s->SndWnd = wnd;
    }

    BOOLEAN ackNow = FALSE;
    if (len) {
        if (seq == s->RcvNxt && !s->PeerFin) {
            if (len > s->RcvCap - s->RcvLen) GrowReceive(s, s->RcvLen + len);
            ULONG take = MIN(len, s->RcvCap - s->RcvLen);
            for (ULONG i = 0; i < take; i++) s->RcvBuf[(s->RcvHead + s->RcvLen + i) % s->RcvCap] = data[i];
            s->RcvLen += take;
            s->RcvNxt += take;
            if (take) Signal(s);
            if (take < len) flags &= ~F_FIN;                         /* the FIN comes again with the rest */
        } else flags &= ~F_FIN;
        ackNow = TRUE;
    }
    if ((flags & F_FIN) && seq + len == s->RcvNxt && !s->PeerFin) {
        s->RcvNxt++;
        s->PeerFin = TRUE;
        ackNow = TRUE;
        if (s->State == TCP_ESTABLISHED) s->State = TCP_CLOSE_WAIT;
        else if (s->State == TCP_FIN_WAIT_1 || s->State == TCP_FIN_WAIT_2) {
            s->State = TCP_TIME_WAIT;
            s->Deadline = KeQueryTickCount() + 2000;
        }
        Signal(s);
    } else if ((flags & F_FIN) && s->PeerFin) ackNow = TRUE;
    if (ackNow) SendAck(s);
    Output(s);
}

VOID NetTcpUnreachable(ULONG Dst, PUCHAR TcpHeader, UCHAR Code)
{
    USHORT sport = GET16(TcpHeader), dport = GET16(TcpHeader + 2);
    for (PLIST_ENTRY e = Sockets.Flink; e != &Sockets; e = e->Flink) {
        NET_SOCKET *s = CONTAINING_RECORD(e, NET_SOCKET, Link);
        if (s->State == TCP_SYN_SENT && s->RemoteIp == Dst && s->LocalPort == sport && s->RemotePort == dport)
            Fail(s, Code == 3 ? STATUS_CONNECTION_REFUSED : STATUS_HOST_UNREACHABLE);
    }
}

/* ------------------------------------------------------------ timers */
static VOID Destroy(NET_SOCKET *s)
{
    RemoveEntryList(&s->Link);
    ExFreePool(s->SndBuf);
    ExFreePool(s->RcvBuf);
    ExFreePool(s);
}

VOID NetTcpTimer(VOID)
{
    ULONGLONG now = KeQueryTickCount();
    for (PLIST_ENTRY e = Sockets.Flink; e != &Sockets;) {
        NET_SOCKET *s = CONTAINING_RECORD(e, NET_SOCKET, Link);
        e = e->Flink;
        if (s->State == TCP_TIME_WAIT && now >= s->Deadline) s->State = TCP_CLOSED;
        if (s->AppClosed && s->State != TCP_CLOSED && s->Deadline && now >= s->Deadline) {
            /* gave up waiting for an orderly close */
            Reset(s->RemoteIp, s->LocalPort, s->RemotePort, s->SndNxt, s->RcvNxt, TRUE);
            s->State = TCP_CLOSED;
        }
        if (s->State == TCP_CLOSED) {
            if (s->AppClosed) Destroy(s);
            continue;
        }
        if (s->RtoAt && now >= s->RtoAt) {
            if (++s->Retries > MAX_RETRIES) { Fail(s, STATUS_IO_TIMEOUT); continue; }
            s->Timing = FALSE;
            s->Rto = MIN(s->Rto * 2, (ULONG)RTO_MAX);
            if (s->State == TCP_SYN_RCVD) {
                Segment(s, s->Iss, F_SYN | F_ACK, NULL, 0);
                ArmTimer(s);
                continue;
            }
            if (s->State == TCP_SYN_SENT) {
                Segment(s, s->Iss, F_SYN, NULL, 0);
                ArmTimer(s);
                continue;
            }
            /* go back to the first unacknowledged byte */
            s->SndNxt = s->SndUna;
            if (s->FinSent) { s->FinSent = FALSE; if (s->State == TCP_FIN_WAIT_1) s->State = TCP_ESTABLISHED;
                              else if (s->State == TCP_LAST_ACK) s->State = TCP_CLOSE_WAIT; }
            ULONG wnd = s->SndWnd;
            if (!wnd) s->SndWnd = 1;                       /* probe a closed window */
            s->RtoAt = 0;
            Output(s);
            s->SndWnd = wnd;
            if (!s->RtoAt) ArmTimer(s);
        }
    }
}

VOID NetTcpInitialize(VOID)
{
    InitializeListHead(&Sockets);
    InitializeListHead(&Listeners);
    NextPort = (USHORT)(49152 + NetRandom() % 16000);
}

static VOID SignalListener(NET_LISTENER *l)
{
    KeSetEvent(&l->Event, 0, FALSE);
    if (l->Notify) l->Notify(l->NotifyContext);
}

/* ------------------------------------------------------------ the socket calls */
static NTSTATUS Wait(NET_SOCKET *s, ULONGLONG Until)
{
    ULONGLONG now = KeQueryTickCount();
    if (now >= Until) return STATUS_IO_TIMEOUT;
    LARGE_INTEGER t = { .QuadPart = -(LONGLONG)(Until - now) * 10000 };
    KeWaitForSingleObject(&s->Event, Executive, KernelMode, FALSE, &t);
    return STATUS_SUCCESS;
}

/* the SYN goes out; NetTcpStatus says how it went (px64's non-blocking connect) */
NTSTATUS NetTcpConnectStart(ULONG Address, USHORT Port, PNET_SOCKET *Socket)
{
    *Socket = NULL;
    if (!NetCfg.Configured && !NetIsLocal(Address)) return STATUS_NETWORK_UNREACHABLE;
    NET_SOCKET *s = NewSocket();
    if (!s) return STATUS_INSUFFICIENT_RESOURCES;
    ExAcquireFastMutex(&NetLock);
    s->RemoteIp = Address;
    s->RemotePort = Port;
    s->LocalPort = NextPort;
    NextPort = NextPort >= 65000 ? 49152 : NextPort + 1;
    s->Iss = NetRandom();
    s->SndUna = s->Iss;
    s->SndNxt = s->Iss + 1;
    s->PeerMss = 536;
    s->Rto = 1000;
    s->State = TCP_SYN_SENT;
    InsertTailList(&Sockets, &s->Link);
    s->Timing = TRUE;
    s->SentAt = KeQueryTickCount();
    Segment(s, s->Iss, F_SYN, NULL, 0);
    ArmTimer(s);
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    *Socket = s;
    return STATUS_SUCCESS;
}

NTSTATUS NetTcpStatus(PNET_SOCKET s)
{
    ExAcquireFastMutex(&NetLock);
    NTSTATUS st = s->State == TCP_SYN_SENT ? STATUS_PENDING
                : s->Error ? s->Error
                : s->State == TCP_CLOSED && !s->PeerFin ? STATUS_CONNECTION_RESET : STATUS_SUCCESS;
    ExReleaseFastMutex(&NetLock);
    return st;
}

NTSTATUS NetTcpConnect(ULONG Address, USHORT Port, ULONG TimeoutMs, PNET_SOCKET *Socket)
{
    NET_SOCKET *s;
    NTSTATUS st = NetTcpConnectStart(Address, Port, &s);
    *Socket = NULL;
    if (!NT_SUCCESS(st)) return st;
    ULONGLONG until = KeQueryTickCount() + TimeoutMs;
    ExAcquireFastMutex(&NetLock);
    while (s->State == TCP_SYN_SENT) {
        KeClearEvent(&s->Event);
        ExReleaseFastMutex(&NetLock);
        st = Wait(s, until);
        ExAcquireFastMutex(&NetLock);
        if (st == STATUS_IO_TIMEOUT && s->State == TCP_SYN_SENT) break;
        st = STATUS_SUCCESS;
    }
    if (s->State != TCP_ESTABLISHED) {
        if (st == STATUS_SUCCESS) st = s->Error ? s->Error : STATUS_CONNECTION_REFUSED;
        s->State = TCP_CLOSED;
        s->AppClosed = TRUE;
        ExReleaseFastMutex(&NetLock);
        return st;
    }
    ExReleaseFastMutex(&NetLock);
    *Socket = s;
    return STATUS_SUCCESS;
}

NTSTATUS NetTcpSend(PNET_SOCKET s, const VOID *Data, ULONG Length, ULONG TimeoutMs)
{
    const UCHAR *d = Data;
    ULONGLONG until = KeQueryTickCount() + TimeoutMs;
    ExAcquireFastMutex(&NetLock);
    NTSTATUS st = STATUS_SUCCESS;
    while (Length) {
        if (s->Error || s->State == TCP_CLOSED || s->FinQueued) { st = s->Error ? s->Error : STATUS_CONNECTION_RESET; break; }
        ULONG room = BUF_SIZE - s->SndLen, n = MIN(room, Length);
        if (n) {
            for (ULONG i = 0; i < n; i++) s->SndBuf[(s->SndHead + s->SndLen + i) % BUF_SIZE] = d[i];
            s->SndLen += n;
            d += n;
            Length -= n;
            Output(s);
            continue;
        }
        KeClearEvent(&s->Event);
        ExReleaseFastMutex(&NetLock);
        NetSignal();
        st = Wait(s, until);
        ExAcquireFastMutex(&NetLock);
        if (st == STATUS_IO_TIMEOUT) break;
    }
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    return st;
}

NTSTATUS NetTcpRecv(PNET_SOCKET s, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    PUCHAR b = Buffer;
    *Got = 0;
    ULONGLONG until = KeQueryTickCount() + TimeoutMs;
    ExAcquireFastMutex(&NetLock);
    NTSTATUS st = STATUS_SUCCESS;
    for (;;) {
        if (s->RcvLen) {
            ULONG n = MIN(Length, s->RcvLen);
            for (ULONG i = 0; i < n; i++) b[i] = s->RcvBuf[(s->RcvHead + i) % s->RcvCap];
            s->RcvHead = (s->RcvHead + n) % s->RcvCap;
            s->RcvLen -= n;
            *Got = n;
            /* tell the sender there's room again once a good part of the buffer is free */
            if (s->State != TCP_CLOSED && s->AdvertisedWindow < 16384 && Free(s) >= 16384) SendAck(s);
            break;
        }
        if (s->PeerFin) break;                                    /* end of the stream */
        if (s->Error || s->State == TCP_CLOSED) { st = s->Error ? s->Error : STATUS_CONNECTION_RESET; break; }
        KeClearEvent(&s->Event);
        ExReleaseFastMutex(&NetLock);
        st = Wait(s, until);
        ExAcquireFastMutex(&NetLock);
        if (st == STATUS_IO_TIMEOUT) break;
    }
    ExReleaseFastMutex(&NetLock);
    return st;
}

BOOLEAN NetTcpReadable(PNET_SOCKET s)
{
    return s->RcvLen || s->PeerFin || s->Error || s->State == TCP_CLOSED;
}

VOID NetTcpClose(PNET_SOCKET s)
{
    if (!s) return;
    ExAcquireFastMutex(&NetLock);
    s->Notify = NULL;
    s->AppClosed = TRUE;
    s->Deadline = KeQueryTickCount() + 30000;
    if (s->State == TCP_ESTABLISHED || s->State == TCP_CLOSE_WAIT) {
        s->FinQueued = TRUE;
        Output(s);
    } else if (s->State == TCP_SYN_SENT) s->State = TCP_CLOSED;
    ExReleaseFastMutex(&NetLock);
    NetSignal();
}

VOID NetTcpAbort(PNET_SOCKET s)
{
    if (!s) return;
    ExAcquireFastMutex(&NetLock);
    s->Notify = NULL;
    if (s->State != TCP_CLOSED) {
        Reset(s->RemoteIp, s->LocalPort, s->RemotePort, s->SndNxt, s->RcvNxt, TRUE);
        Fail(s, STATUS_CANCELLED);
    }
    ExReleaseFastMutex(&NetLock);
}

/* ------------------------------------------------------------ servers */
NTSTATUS NetTcpListen(USHORT Port, PNET_LISTENER *Listener) { return NetTcpListenEx(Port, TRUE, Listener); }

NTSTATUS NetTcpListenEx(USHORT Port, BOOLEAN AskFirewall, PNET_LISTENER *Listener)
{
    *Listener = NULL;
    ExAcquireFastMutex(&NetLock);
    for (PLIST_ENTRY e = Listeners.Flink; e != &Listeners; e = e->Flink)
        if (CONTAINING_RECORD(e, NET_LISTENER, Link)->Port == Port && !CONTAINING_RECORD(e, NET_LISTENER, Link)->Closed) {
            ExReleaseFastMutex(&NetLock);
            return STATUS_ADDRESS_ALREADY_EXISTS;
        }
    if (!Port) {                                            /* any free port (px64's bind to port 0) */
        for (ULONG tries = 0; tries < 16000 && !Port; tries++) {
            USHORT p = NextPort;
            NextPort = NextPort >= 65000 ? 49152 : NextPort + 1;
            BOOLEAN used = FALSE;
            for (PLIST_ENTRY e = Listeners.Flink; e != &Listeners; e = e->Flink)
                if (CONTAINING_RECORD(e, NET_LISTENER, Link)->Port == p) used = TRUE;
            if (!used) Port = p;
        }
    }
    NET_LISTENER *l = ExAllocatePoolZero(NonPagedPool, sizeof(NET_LISTENER), 'nsLN');
    if (!l) { ExReleaseFastMutex(&NetLock); return STATUS_INSUFFICIENT_RESOURCES; }
    l->Port = Port;
    KeInitializeEvent(&l->Event, NotificationEvent, FALSE);
    InsertTailList(&Listeners, &l->Link);
    ExReleaseFastMutex(&NetLock);
    if (AskFirewall) DbgPrint("Net: listening on TCP port %u\n", Port);
    if (AskFirewall) NetFwListening(6, Port);
    *Listener = l;
    return STATUS_SUCCESS;
}

NTSTATUS NetTcpAccept(PNET_LISTENER l, ULONG TimeoutMs, PNET_SOCKET *Socket, PULONG RemoteAddress)
{
    *Socket = NULL;
    ULONGLONG until = KeQueryTickCount() + TimeoutMs;
    ExAcquireFastMutex(&NetLock);
    for (;;) {
        if (l->Closed) { ExReleaseFastMutex(&NetLock); return STATUS_CANCELLED; }
        if (l->Count) {
            NET_SOCKET *s = l->Queue[0];
            memmove(l->Queue, l->Queue + 1, (--l->Count) * sizeof(l->Queue[0]));
            s->Listener = NULL;
            if (RemoteAddress) *RemoteAddress = s->RemoteIp;
            *Socket = s;
            ExReleaseFastMutex(&NetLock);
            return STATUS_SUCCESS;
        }
        ULONGLONG now = KeQueryTickCount();
        if (now >= until) { ExReleaseFastMutex(&NetLock); return STATUS_IO_TIMEOUT; }
        KeClearEvent(&l->Event);
        ExReleaseFastMutex(&NetLock);
        LARGE_INTEGER t = { .QuadPart = -(LONGLONG)(until - now) * 10000 };
        KeWaitForSingleObject(&l->Event, Executive, KernelMode, FALSE, &t);
        ExAcquireFastMutex(&NetLock);
    }
}

/* the port closes; connections still waiting to be accepted are reset */
VOID NetTcpStopListening(PNET_LISTENER l)
{
    if (!l) return;
    ExAcquireFastMutex(&NetLock);
    l->Notify = NULL;
    l->Closed = TRUE;
    for (ULONG i = 0; i < l->Count; i++) {
        NET_SOCKET *s = l->Queue[i];
        Reset(s->RemoteIp, s->LocalPort, s->RemotePort, s->SndNxt, s->RcvNxt, TRUE);
        s->State = TCP_CLOSED;
        s->AppClosed = TRUE;
    }
    l->Count = 0;
    for (PLIST_ENTRY e = Sockets.Flink; e != &Sockets; e = e->Flink) {
        NET_SOCKET *s = CONTAINING_RECORD(e, NET_SOCKET, Link);
        if (s->Listener == l) { s->Listener = NULL; s->State = TCP_CLOSED; }
    }
    SignalListener(l);
    /* the listener itself is kept (an Accept may still be waking up); it's small */
    RemoveEntryList(&l->Link);
    ExReleaseFastMutex(&NetLock);
}

/* ------------------------------------------------------------ for px64's sockets (Milestone 39) */
VOID NetTcpSetNotify(PNET_SOCKET s, NET_TCP_NOTIFY Notify, PVOID Context)
{
    ExAcquireFastMutex(&NetLock);
    s->NotifyContext = Context;
    s->Notify = Notify;
    ExReleaseFastMutex(&NetLock);
}

BOOLEAN NetTcpWritable(PNET_SOCKET s)
{
    return s->State != TCP_SYN_SENT && (s->Error || s->State == TCP_CLOSED || s->FinQueued || s->SndLen < BUF_SIZE);
}

/* what fits in the send buffer now, without waiting */
NTSTATUS NetTcpSendSome(PNET_SOCKET s, const VOID *Data, ULONG Length, PULONG Sent)
{
    const UCHAR *d = Data;
    *Sent = 0;
    ExAcquireFastMutex(&NetLock);
    NTSTATUS st = STATUS_SUCCESS;
    if (s->Error || s->State == TCP_CLOSED || s->FinQueued) st = s->Error ? s->Error : STATUS_CONNECTION_RESET;
    else if (s->State == TCP_SYN_SENT) st = STATUS_PENDING;
    else {
        ULONG n = MIN(BUF_SIZE - s->SndLen, Length);
        for (ULONG i = 0; i < n; i++) s->SndBuf[(s->SndHead + s->SndLen + i) % BUF_SIZE] = d[i];
        s->SndLen += n;
        *Sent = n;
        if (n) Output(s);
    }
    ExReleaseFastMutex(&NetLock);
    NetSignal();
    return st;
}

/* shutdown(SHUT_WR): a FIN after what's queued; receiving goes on */
VOID NetTcpShutdownSend(PNET_SOCKET s)
{
    ExAcquireFastMutex(&NetLock);
    if (s->State == TCP_ESTABLISHED || s->State == TCP_CLOSE_WAIT) { s->FinQueued = TRUE; Output(s); }
    ExReleaseFastMutex(&NetLock);
    NetSignal();
}

ULONG NetTcpPending(PNET_SOCKET s) { return s->RcvLen; }

VOID NetTcpEndpoints(PNET_SOCKET s, PULONG LocalIp, PUSHORT LocalPort, PULONG RemoteIp, PUSHORT RemotePort)
{
    if (LocalIp) *LocalIp = NetSourceFor(s->RemoteIp);
    if (LocalPort) *LocalPort = s->LocalPort;
    if (RemoteIp) *RemoteIp = s->RemoteIp;
    if (RemotePort) *RemotePort = s->RemotePort;
}

VOID NetTcpListenerSetNotify(PNET_LISTENER l, NET_TCP_NOTIFY Notify, PVOID Context)
{
    ExAcquireFastMutex(&NetLock);
    l->NotifyContext = Context;
    l->Notify = Notify;
    ExReleaseFastMutex(&NetLock);
}

BOOLEAN NetTcpAcceptReady(PNET_LISTENER l) { return l->Count != 0 || l->Closed; }
USHORT NetTcpListenerPort(PNET_LISTENER l) { return l->Port; }
