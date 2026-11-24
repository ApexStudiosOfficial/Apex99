/*
 * px64inet.c - 64-bit Linux programs: TCP and UDP over IPv4 (Milestone 39)
 *
 * AF_INET sockets on the kernel's own network stack (kernel/net): TCP streams (connect, with
 * the non-blocking kind wineserver and every event loop use, listen/accept, shutdown) and UDP
 * datagrams (bind, sendto/recvfrom, connect). Nothing here waits on the network itself: the
 * stack calls Notify whenever a connection changes (data, room, the handshake, an error), and
 * that wakes the socket's wait queue, so poll, select and epoll see TCP the same as pipes.
 * Datagrams that come in are queued on the socket by the network's thread.
 *
 * /etc/resolv.conf and /etc/hosts are made here too, from the network's settings, so musl's
 * resolver (getaddrinfo, which Wine's ws2_32 uses) asks the DNS server DHCP gave us.
 *
 * Not here: IPv6 (AF_INET6 is refused, and programs fall back to IPv4), raw sockets, and the
 * socket options that change how TCP behaves (accepted and remembered, but TCP is the stack's).
 */
#include "px64.h"
#ifdef __x86_64__

#define SOCK_STREAM     1
#define SOCK_DGRAM      2
#define SOCK_NONBLOCK   04000
#define SOCK_CLOEXEC    02000000
#define O_NONBLOCK      04000
#define MSG_OOB         0x1
#define MSG_PEEK        0x2
#define MSG_TRUNC       0x20
#define MSG_DONTWAIT    0x40
#define MSG_WAITALL     0x100
#define MSG_NOSIGNAL    0x4000
#define POLLIN      0x001
#define POLLPRI     0x002
#define POLLOUT     0x004
#define POLLERR     0x008
#define POLLHUP     0x010
#define POLLRDNORM  0x040
#define POLLWRNORM  0x100
#define POLLRDHUP   0x2000
#define UDP_QUEUE_BYTES (256u * 1024)
#define UDP_MAX     1472            /* what fits in one Ethernet frame: the stack doesn't fragment */
#define PEEK_MAX    65536

static ULONG Swap32(ULONG v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
static USHORT Swap16(USHORT v) { return (USHORT)((v >> 8) | (v << 8)); }

typedef struct _P64_DGRAM {
    LIST_ENTRY Link;
    ULONG Ip;                       /* host order */
    USHORT Port;
    ULONG Len;
    UCHAR Data[1];
} P64_DGRAM;

enum { I_NEW, I_CONNECTING, I_CONNECTED, I_LISTEN, I_FAILED };

struct _P64_INET {
    LONG Refs;
    UCHAR Type, State;
    BOOLEAN RdShut, WrShut, Bound;
    LONG Error;                     /* SO_ERROR: an errno, cleared when read */
    ULONG BindIp, PeerIp;           /* host order */
    USHORT BindPort, PeerPort;
    PNET_SOCKET Tcp;
    PNET_LISTENER Listener;
    PUCHAR Peek;                    /* bytes MSG_PEEK took from the stream, read first */
    ULONG PeekLen;
    /* the datagram queue: guarded by DISPATCH_LEVEL, as px64's wait queues are */
    LIST_ENTRY Rx;
    ULONG RxBytes, Dropped;
    USHORT UdpPort;                 /* bound with NetUdpBindEx */
    LONG Opt[8];                    /* remembered options: see OptSlot */
    LONGLONG RcvTimeoNs, SndTimeoNs;
    P64_WQ Wq;
};

/* ------------------------------------------------------------ errors and addresses */
static LONG StatusErrno(NTSTATUS St)
{
    switch (St) {
    case STATUS_CONNECTION_REFUSED: return -L_ECONNREFUSED;
    case STATUS_CONNECTION_RESET: return -L_ECONNRESET;
    case STATUS_CANCELLED: return -L_ECONNABORTED;
    case STATUS_HOST_UNREACHABLE: return -L_EHOSTUNREACH;
    case STATUS_NETWORK_UNREACHABLE: return -L_ENETUNREACH;
    case STATUS_IO_TIMEOUT: case STATUS_TIMEOUT: return -L_ETIMEDOUT;
    case STATUS_ADDRESS_ALREADY_EXISTS: return -L_EADDRINUSE;
    case STATUS_INSUFFICIENT_RESOURCES: return -L_ENOMEM;
    default: return -L_ENETUNREACH;
    }
}

/* a sockaddr_in (maybe in kernel memory: sendto builds its msghdr there) */
static BOOLEAN KR(ULONGLONG A, ULONGLONG L, BOOLEAN W)
{
    if ((A >= 0x80000000ull && A < 0x100000000ull) || A >= 0xFFFF800000000000ull) return TRUE;
    return P64UserRange(A, L, W);
}

static LONG GetAddr(ULONGLONG Addr, ULONG Len, PULONG Ip, PUSHORT Port, PBOOLEAN Unspec)
{
    if (Unspec) *Unspec = FALSE;
    if (Len < 2 || !KR(Addr, MIN(Len, 16u), FALSE)) return -L_EFAULT;
    USHORT fam = *(PUSHORT)Addr;
    if (fam == 0 && Unspec) { *Unspec = TRUE; return 0; }  /* AF_UNSPEC: connect() undoes a datagram connect */
    if (fam == 10) return -L_EAFNOSUPPORT;                  /* AF_INET6 */
    if (fam != 2) return -L_EAFNOSUPPORT;
    if (Len < 8) return -L_EINVAL;
    *Port = Swap16(*(PUSHORT)(Addr + 2));
    *Ip = Swap32(*(PULONG)(Addr + 4));
    return 0;
}

static VOID PutAddr(ULONG Ip, USHORT Port, ULONGLONG Addr, ULONGLONG LenPtr, BOOLEAN Kernel)
{
    if (!Addr || !LenPtr) return;
    if (!Kernel && !P64UserRange(LenPtr, 4, TRUE)) return;
    UCHAR a[16];
    memset(a, 0, sizeof(a));
    *(PUSHORT)a = 2;
    *(PUSHORT)(a + 2) = Swap16(Port);
    *(PULONG)(a + 4) = Swap32(Ip);
    ULONG room = *(PULONG)LenPtr, c = MIN(room, 16u);
    if (c && (Kernel ? KR(Addr, c, TRUE) : P64UserRange(Addr, c, TRUE))) memcpy((PVOID)Addr, a, c);
    *(PULONG)LenPtr = 16;
}

static ULONG LocalIp(VOID)
{
    NET_CONFIG c;
    NetQueryConfig(&c);
    return c.Address;
}

/* ------------------------------------------------------------ the socket object */
static VOID Notify(PVOID Context) { P64WqWake(&((P64_INET *)Context)->Wq); }

static VOID UdpIn(PVOID Context, ULONG Src, USHORT SrcPort, PUCHAR Data, ULONG Length)
{
    P64_INET *s = Context;
    P64_DGRAM *d = ExAllocatePoolWithTag(NonPagedPool, sizeof(P64_DGRAM) + Length, 'gD46');
    if (!d) return;
    d->Ip = Src;
    d->Port = SrcPort;
    d->Len = Length;
    memcpy(d->Data, Data, Length);
    KIRQL q;
    KeRaiseIrql(DISPATCH_LEVEL, &q);
    BOOLEAN keep = s->RxBytes + Length <= UDP_QUEUE_BYTES;
    if (keep) { InsertTailList(&s->Rx, &d->Link); s->RxBytes += Length + 1; }
    else s->Dropped++;
    KeLowerIrql(q);
    if (!keep) ExFreePool(d);
    P64WqWake(&s->Wq);
}

static P64_INET *NewInet(UCHAR Type)
{
    P64_INET *s = ExAllocatePoolZero(NonPagedPool, sizeof(P64_INET), 'nI46');
    if (!s) return NULL;
    s->Refs = 1;
    s->Type = Type;
    InitializeListHead(&s->Rx);
    P64WqInit(&s->Wq);
    return s;
}

static LONG NewInetFd(P64_INET *S, ULONG Flags)
{
    PP64_FILE f = P64NewFile(P64F_INET);
    if (!f) return -L_ENOMEM;
    f->Inet = S;
    f->Flags = 2 | (Flags & SOCK_NONBLOCK);
    LONG fd = P64FdAlloc(f, 0, (Flags & SOCK_CLOEXEC) != 0);
    if (fd < 0) { f->Inet = NULL; P64FileRelease(f); }
    return fd;
}

VOID P64InetRelease(P64_INET *S)
{
    if (!S || InterlockedDecrement(&S->Refs) > 0) return;
    if (S->Tcp) NetTcpClose(S->Tcp);                /* no more Notify after this */
    if (S->Listener) NetTcpStopListening(S->Listener);
    if (S->UdpPort) NetUdpUnbindEx(S->UdpPort);     /* no more UdpIn after this */
    while (!IsListEmpty(&S->Rx)) ExFreePool(CONTAINING_RECORD(RemoveHeadList(&S->Rx), P64_DGRAM, Link));
    if (S->Peek) ExFreePool(S->Peek);
    ExFreePool(S);
}

P64_WQ *P64InetWq(P64_INET *S) { return &S->Wq; }

LONG P64InetSocket(ULONG Type, ULONG Proto)
{
    ULONG t = Type & 0xF;
    if (t == SOCK_STREAM) { if (Proto && Proto != 6) return -L_EPROTONOSUPPORT; }
    else if (t == SOCK_DGRAM) { if (Proto && Proto != 17) return -L_EPROTONOSUPPORT; }   /* not ICMP "ping" sockets */
    else return t == 3 ? -L_EPERM : -L_EPROTONOSUPPORT;    /* SOCK_RAW: as for an ordinary user */
    P64_INET *s = NewInet((UCHAR)t);
    if (!s) return -L_ENOMEM;
    LONG fd = NewInetFd(s, Type);
    if (fd < 0) P64InetRelease(s);
    return fd;
}

/* a connect that was under way: how it went */
static VOID Refresh(P64_INET *S)
{
    if (S->State != I_CONNECTING) return;
    NTSTATUS st = NetTcpStatus(S->Tcp);
    if (st == STATUS_PENDING) return;
    if (NT_SUCCESS(st)) { S->State = I_CONNECTED; return; }
    S->State = I_FAILED;
    S->Error = -StatusErrno(st);
}

/* a datagram socket gets a port the first time it needs one */
static LONG UdpBind(P64_INET *S, USHORT Port)
{
    if (S->UdpPort) return Port && Port != S->UdpPort ? -L_EINVAL : 0;
    USHORT p = Port;
    NTSTATUS st = NetUdpBindEx(&p, Port && (S->BindIp >> 24) != 127, UdpIn, S);
    if (!NT_SUCCESS(st)) return st == STATUS_ADDRESS_ALREADY_EXISTS ? -L_EADDRINUSE : -L_ENOMEM;
    S->UdpPort = p;
    S->BindPort = p;
    S->Bound = TRUE;
    return 0;
}

ULONG P64InetPoll(P64_INET *S, ULONG Events)
{
    UNREFERENCED_PARAMETER(Events);
    ULONG r = 0;
    if (S->Type == SOCK_DGRAM) {
        if (!IsListEmpty(&S->Rx)) r |= POLLIN | POLLRDNORM;
        return r | POLLOUT | POLLWRNORM;
    }
    Refresh(S);
    switch (S->State) {
    case I_NEW: return POLLOUT | POLLHUP;
    case I_CONNECTING: return 0;
    case I_FAILED: return POLLOUT | POLLERR | POLLHUP;
    case I_LISTEN: return NetTcpAcceptReady(S->Listener) ? POLLIN | POLLRDNORM : 0;
    }
    NTSTATUS st = NetTcpStatus(S->Tcp);
    if (S->PeekLen || NetTcpReadable(S->Tcp) || S->RdShut) r |= POLLIN | POLLRDNORM;
    if (!NT_SUCCESS(st)) r |= POLLERR | POLLHUP;
    else if (NetTcpReadable(S->Tcp) && !NetTcpPending(S->Tcp) && !S->PeekLen) r |= POLLRDHUP;   /* the other side finished */
    if (NetTcpWritable(S->Tcp) || S->WrShut) r |= POLLOUT | POLLWRNORM;
    return r;
}

LONG P64InetPending(P64_INET *S)
{
    if (S->Type == SOCK_DGRAM) {
        KIRQL q;
        KeRaiseIrql(DISPATCH_LEVEL, &q);
        LONG n = IsListEmpty(&S->Rx) ? 0 : (LONG)CONTAINING_RECORD(S->Rx.Flink, P64_DGRAM, Link)->Len;
        KeLowerIrql(q);
        return n;
    }
    return S->State == I_CONNECTED ? (LONG)(S->PeekLen + NetTcpPending(S->Tcp)) : 0;
}

/* ------------------------------------------------------------ waiting */
/* sleeps until the socket changes (or the deadline, or a signal): 0, -L_ETIMEDOUT, -L_EINTR */
typedef struct { P64_WAITENT We; BOOLEAN On; } WAITER;
static VOID WaitStart(P64_INET *S, WAITER *W) { if (!W->On) { P64WqAdd(&S->Wq, &W->We); W->On = TRUE; } }
static VOID WaitEnd(WAITER *W) { if (W->On) { P64WqDel(&W->We); W->On = FALSE; } }

/* ------------------------------------------------------------ connecting */
static LONG Bind(P64_INET *S, ULONGLONG Addr, ULONG Len)
{
    ULONG ip; USHORT port;
    LONG r = GetAddr(Addr, Len, &ip, &port, NULL);
    if (r) return r;
    if (S->Bound && S->Type == SOCK_STREAM) return -L_EINVAL;
    ULONG me = LocalIp();
    if (ip && ip != me && (ip >> 24) != 127 && ip != 0xFFFFFFFF) return -L_EADDRNOTAVAIL;
    S->BindIp = ip;
    if (S->Type == SOCK_DGRAM) return UdpBind(S, port);
    S->BindPort = port;
    S->Bound = TRUE;
    return 0;
}

static LONG Listen(P64_INET *S)
{
    if (S->Type != SOCK_STREAM) return -L_EOPNOTSUPP;
    if (S->State == I_LISTEN) return 0;
    if (S->State != I_NEW) return -L_EINVAL;
    /* the firewall asks about a port a program chose, for everyone; not about loopback or any-port */
    BOOLEAN ask = S->BindPort && (S->BindIp >> 24) != 127;
    NTSTATUS st = NetTcpListenEx(S->BindPort, ask, &S->Listener);
    if (!NT_SUCCESS(st)) return StatusErrno(st);
    NetTcpListenerSetNotify(S->Listener, Notify, S);
    S->BindPort = NetTcpListenerPort(S->Listener);
    S->Bound = TRUE;
    S->State = I_LISTEN;
    return 0;
}

static LONG Connect(PP64_FILE F, P64_INET *S, ULONGLONG Addr, ULONG Len)
{
    ULONG ip; USHORT port;
    BOOLEAN unspec;
    LONG r = GetAddr(Addr, Len, &ip, &port, &unspec);
    if (r) return r;
    if (S->Type == SOCK_DGRAM) {
        if (unspec) { S->PeerIp = 0; S->PeerPort = 0; S->State = I_NEW; return 0; }
        r = UdpBind(S, 0);
        if (r) return r;
        S->PeerIp = ip ? ip : 0x7F000001;
        S->PeerPort = port;
        S->State = I_CONNECTED;
        return 0;
    }
    if (unspec) return -L_EAFNOSUPPORT;
    Refresh(S);
    if (S->State == I_CONNECTING) return -L_EALREADY;
    if (S->State == I_CONNECTED) return -L_EISCONN;
    if (S->State == I_LISTEN) return -L_EINVAL;
    if (S->State == I_FAILED) {                     /* a non-blocking connect failed: say so once, then let it try again */
        if (S->Error) { LONG e = S->Error; S->Error = 0; return -e; }
        if (S->Tcp) { NetTcpClose(S->Tcp); S->Tcp = NULL; }
        S->State = I_NEW;
    }
    if (!ip) ip = 0x7F000001;                       /* 0.0.0.0: this computer */
    NTSTATUS st = NetTcpConnectStart(ip, port, &S->Tcp);
    if (!NT_SUCCESS(st)) return StatusErrno(st);
    S->PeerIp = ip;
    S->PeerPort = port;
    S->State = I_CONNECTING;
    NetTcpSetNotify(S->Tcp, Notify, S);
    Refresh(S);
    if (S->State == I_CONNECTING && (F->Flags & O_NONBLOCK)) return -L_EINPROGRESS;
    WAITER w = { 0 };
    r = 0;
    for (;;) {
        WaitStart(S, &w);
        Refresh(S);
        if (S->State != I_CONNECTING) break;
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
        r = 0;
    }
    WaitEnd(&w);
    if (r) return r;                                /* interrupted: it goes on connecting, as on Linux */
    if (S->State == I_FAILED) { LONG e = S->Error; S->Error = 0; return -e; }
    return 0;
}

static LONG Accept(PP64_FILE F, P64_INET *S, ULONGLONG Addr, ULONGLONG LenPtr, ULONG Flags)
{
    if (S->State != I_LISTEN) return -L_EINVAL;
    WAITER w = { 0 };
    LONG r;
    for (;;) {
        WaitStart(S, &w);
        PNET_SOCKET t;
        ULONG ip;
        NTSTATUS st = NetTcpAccept(S->Listener, 0, &t, &ip);
        if (NT_SUCCESS(st)) {
            P64_INET *n = NewInet(SOCK_STREAM);
            if (!n) { NetTcpClose(t); r = -L_ENOMEM; break; }
            n->Tcp = t;
            n->State = I_CONNECTED;
            n->Bound = TRUE;
            NetTcpEndpoints(t, &n->BindIp, &n->BindPort, &n->PeerIp, &n->PeerPort);
            NetTcpSetNotify(t, Notify, n);
            r = NewInetFd(n, Flags);
            if (r < 0) P64InetRelease(n);
            else PutAddr(n->PeerIp, n->PeerPort, Addr, LenPtr, FALSE);
            break;
        }
        if (st == STATUS_CANCELLED) { r = -L_EINVAL; break; }
        if (F->Flags & O_NONBLOCK) { r = -L_EAGAIN; break; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    WaitEnd(&w);
    return r;
}

/* ------------------------------------------------------------ TCP data */
static LONG TcpRecv(PP64_FILE F, P64_INET *S, PUCHAR Buf, ULONG Len, ULONG Flags)
{
    Refresh(S);
    if (S->State == I_FAILED) { LONG e = S->Error; S->Error = 0; return e ? -e : -L_ENOTCONN; }
    if (S->State != I_CONNECTED) return S->State == I_CONNECTING ? -L_EAGAIN : -L_ENOTCONN;
    if (Flags & MSG_OOB) return -L_EINVAL;
    if (!Len) return 0;
    BOOLEAN nonblock = (F->Flags & O_NONBLOCK) || (Flags & MSG_DONTWAIT);
    ULONGLONG deadline = S->RcvTimeoNs ? P64Deadline(S->RcvTimeoNs) : 0;
    WAITER w = { 0 };
    ULONG got = 0;
    LONG r = 0;
    for (;;) {
        if (Flags & MSG_PEEK) {
            if (!S->Peek) S->Peek = ExAllocatePoolWithTag(NonPagedPool, PEEK_MAX, 'kP46');
            if (!S->Peek) { r = -L_ENOMEM; break; }
            ULONG more = 0;
            NTSTATUS st = STATUS_IO_TIMEOUT;
            if (S->PeekLen < MIN(Len, (ULONG)PEEK_MAX))
                st = NetTcpRecv(S->Tcp, S->Peek + S->PeekLen, MIN(Len, (ULONG)PEEK_MAX) - S->PeekLen, &more, 0);
            S->PeekLen += more;
            if (S->PeekLen) { got = MIN(Len, S->PeekLen); memcpy(Buf, S->Peek, got); break; }
            if (st == STATUS_SUCCESS) break;                            /* the end of the stream */
            if (!NT_SUCCESS(st) && st != STATUS_IO_TIMEOUT) { r = StatusErrno(st); break; }
        } else if (S->PeekLen) {
            ULONG n = MIN(Len - got, S->PeekLen);
            memcpy(Buf + got, S->Peek, n);
            memmove(S->Peek, S->Peek + n, S->PeekLen - n);
            S->PeekLen -= n;
            got += n;
            if (got < Len) {                                        /* and what else is there already */
                ULONG more = 0;
                NetTcpRecv(S->Tcp, Buf + got, Len - got, &more, 0);
                got += more;
            }
            if (got == Len || !(Flags & MSG_WAITALL)) break;
            continue;
        } else {
            ULONG n = 0;
            NTSTATUS st = NetTcpRecv(S->Tcp, Buf + got, Len - got, &n, 0);
            got += n;
            if (st == STATUS_SUCCESS && !n) break;                  /* the end of the stream */
            if (!NT_SUCCESS(st) && st != STATUS_IO_TIMEOUT) { if (!got) r = StatusErrno(st); break; }
            if (got && (got == Len || !(Flags & MSG_WAITALL))) break;
        }
        if (S->RdShut) break;
        if (nonblock) { if (!got) r = -L_EAGAIN; break; }
        WaitStart(S, &w);
        if (NetTcpReadable(S->Tcp)) continue;                       /* came while we got ready to wait */
        LONG b = P64Block(deadline, TRUE);
        if (b == -L_EINTR || b == -L_ETIMEDOUT) { if (!got) r = b == -L_EINTR ? b : -L_EAGAIN; break; }
    }
    WaitEnd(&w);
    return r ? r : (LONG)got;
}

static LONG TcpSend(PP64_FILE F, P64_INET *S, PUCHAR Buf, ULONG Len, ULONG Flags)
{
    Refresh(S);
    if (S->State == I_FAILED) { LONG e = S->Error; S->Error = 0; return e ? -e : -L_EPIPE; }
    if (S->State != I_CONNECTED) return S->State == I_CONNECTING ? -L_EAGAIN : -L_ENOTCONN;
    BOOLEAN nonblock = (F->Flags & O_NONBLOCK) || (Flags & MSG_DONTWAIT);
    ULONGLONG deadline = S->SndTimeoNs ? P64Deadline(S->SndTimeoNs) : 0;
    WAITER w = { 0 };
    ULONG done = 0;
    LONG r = 0;
    for (;;) {
        if (S->WrShut) { r = -L_EPIPE; break; }
        ULONG n = 0;
        NTSTATUS st = NetTcpSendSome(S->Tcp, Buf + done, Len - done, &n);
        done += n;
        if (!NT_SUCCESS(st)) { r = st == STATUS_CONNECTION_RESET ? -L_EPIPE : StatusErrno(st); break; }
        if (done >= Len) break;
        if (nonblock) { if (!done) r = -L_EAGAIN; break; }
        WaitStart(S, &w);
        if (NetTcpWritable(S->Tcp)) continue;
        LONG b = P64Block(deadline, TRUE);
        if (b == -L_EINTR || b == -L_ETIMEDOUT) { if (!done) r = b == -L_EINTR ? b : -L_EAGAIN; break; }
    }
    WaitEnd(&w);
    if (r == -L_EPIPE && !done && !(Flags & MSG_NOSIGNAL)) P64SendSignal(P64CurrentProcess(), P64CurrentThread(), 13, NULL);
    return done ? (LONG)done : r;
}

/* ------------------------------------------------------------ UDP data */
static LONG UdpRecv(PP64_FILE F, P64_INET *S, PUCHAR Buf, ULONG Len, ULONG Flags, PULONG FromIp, PUSHORT FromPort, PULONG OutFlags)
{
    BOOLEAN nonblock = (F->Flags & O_NONBLOCK) || (Flags & MSG_DONTWAIT);
    ULONGLONG deadline = S->RcvTimeoNs ? P64Deadline(S->RcvTimeoNs) : 0;
    WAITER w = { 0 };
    LONG r;
    *OutFlags = 0;
    if (!S->UdpPort) { r = UdpBind(S, 0); if (r) return r; }
    for (;;) {
        KIRQL q;
        KeRaiseIrql(DISPATCH_LEVEL, &q);
        P64_DGRAM *d = NULL;
        if (!IsListEmpty(&S->Rx)) {
            d = CONTAINING_RECORD(S->Rx.Flink, P64_DGRAM, Link);
            if (!(Flags & MSG_PEEK)) { RemoveEntryList(&d->Link); S->RxBytes -= d->Len + 1; }
        }
        ULONG n = 0;
        if (d) {
            n = MIN(Len, d->Len);
            memcpy(Buf, d->Data, n);
            *FromIp = d->Ip;
            *FromPort = d->Port;
            if (d->Len > Len) *OutFlags |= MSG_TRUNC;
            r = (Flags & MSG_TRUNC) ? (LONG)d->Len : (LONG)n;
        }
        KeLowerIrql(q);
        if (d) { if (!(Flags & MSG_PEEK)) ExFreePool(d); break; }
        if (nonblock) { r = -L_EAGAIN; break; }
        WaitStart(S, &w);
        if (!IsListEmpty(&S->Rx)) continue;
        LONG b = P64Block(deadline, TRUE);
        if (b == -L_EINTR) { r = b; break; }
        if (b == -L_ETIMEDOUT) { r = -L_EAGAIN; break; }
    }
    WaitEnd(&w);
    return r;
}

static LONG UdpSend(P64_INET *S, PUCHAR Buf, ULONG Len, BOOLEAN HaveTo, ULONG Ip, USHORT Port)
{
    if (!HaveTo) {
        if (S->State != I_CONNECTED) return -L_EDESTADDRREQ;
        Ip = S->PeerIp;
        Port = S->PeerPort;
    }
    if (Len > UDP_MAX) return -L_EMSGSIZE;
    LONG r = UdpBind(S, 0);
    if (r) return r;
    if (!Ip) Ip = 0x7F000001;
    NTSTATUS st = NetUdpSendEx(Ip, S->UdpPort, Port, Buf, Len);
    return NT_SUCCESS(st) ? (LONG)Len : StatusErrno(st);
}

/* read() and write() */
LONG P64InetRw(PP64_FILE F, PVOID Buf, ULONG Len, BOOLEAN Write)
{
    P64_INET *s = F->Inet;
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX(MIN(Len, 1u << 20), 1u), 'bI46');
    if (!k) return -L_ENOMEM;
    Len = MIN(Len, 1u << 20);
    LONG r;
    if (Write) {
        memcpy(k, Buf, Len);
        r = s->Type == SOCK_STREAM ? TcpSend(F, s, k, Len, 0) : UdpSend(s, k, Len, FALSE, 0, 0);
    } else {
        if (s->Type == SOCK_STREAM) r = TcpRecv(F, s, k, Len, 0);
        else { ULONG ip, of; USHORT port; r = UdpRecv(F, s, k, Len, 0, &ip, &port, &of); }
        if (r > 0) memcpy(Buf, k, r);
    }
    ExFreePool(k);
    return r;
}

/* ------------------------------------------------------------ sendmsg and recvmsg */
/* struct msghdr: name, namelen, iov, iovlen, control, controllen, flags */
static LONG SendMsg(PP64_FILE F, P64_INET *S, ULONGLONG Msg, ULONG Flags)
{
    if (!KR(Msg, 56, FALSE)) return -L_EFAULT;
    PULONGLONG m = (PULONGLONG)Msg;
    ULONGLONG name = m[0], iov = m[2], iovlen = m[3];
    ULONG namelen = (ULONG)m[1];
    if (iovlen > 1024 || !KR(iov, iovlen * 16, FALSE)) return -L_EFAULT;
    ULONGLONG total = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) total += ((PULONGLONG)iov)[i * 2 + 1];
    if (total > 16u << 20) return -L_EMSGSIZE;
    BOOLEAN haveTo = FALSE;
    ULONG ip = 0; USHORT port = 0;
    if (name && namelen) {
        if (S->Type == SOCK_STREAM) { Refresh(S); if (S->State != I_CONNECTED) return -L_ENOTCONN; }
        else { LONG e = GetAddr(name, namelen, &ip, &port, NULL); if (e) return e; haveTo = TRUE; }
    }
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX((ULONG)total, 1u), 'bI46');
    if (!k) return -L_ENOMEM;
    LONG r = 0;
    ULONGLONG o = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) {
        ULONGLONG b = ((PULONGLONG)iov)[i * 2], l = ((PULONGLONG)iov)[i * 2 + 1];
        if (!l) continue;
        if (!P64UserRange(b, l, FALSE)) { r = -L_EFAULT; goto done; }
        memcpy(k + o, (PVOID)b, l);
        o += l;
    }
    r = S->Type == SOCK_STREAM ? TcpSend(F, S, k, (ULONG)total, Flags) : UdpSend(S, k, (ULONG)total, haveTo, ip, port);
done:
    ExFreePool(k);
    return r;
}

static LONG RecvMsg(PP64_FILE F, P64_INET *S, ULONGLONG Msg, ULONG Flags)
{
    if (!KR(Msg, 56, TRUE)) return -L_EFAULT;
    PULONGLONG m = (PULONGLONG)Msg;
    ULONGLONG name = m[0], iov = m[2], iovlen = m[3];
    if (iovlen > 1024 || !KR(iov, iovlen * 16, FALSE)) return -L_EFAULT;
    ULONGLONG total = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) total += ((PULONGLONG)iov)[i * 2 + 1];
    if (total > 1u << 20) total = 1u << 20;
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX((ULONG)total, 1u), 'bI46');
    if (!k) return -L_ENOMEM;
    ULONG ip = S->PeerIp, of = 0;
    USHORT port = S->PeerPort;
    LONG r = S->Type == SOCK_STREAM ? TcpRecv(F, S, k, (ULONG)total, Flags) : UdpRecv(F, S, k, (ULONG)total, Flags, &ip, &port, &of);
    if (r >= 0) {
        ULONGLONG o = 0, have = MIN((ULONGLONG)r, total);
        for (ULONGLONG i = 0; i < iovlen && o < have; i++) {
            ULONGLONG b = ((PULONGLONG)iov)[i * 2], l = MIN(((PULONGLONG)iov)[i * 2 + 1], have - o);
            if (!l) continue;
            if (!P64UserRange(b, l, TRUE)) { r = -L_EFAULT; break; }
            memcpy((PVOID)b, k + o, l);
            o += l;
        }
    }
    if (r >= 0) {
        m[5] = 0;                                   /* no control messages */
        *(PULONG)(Msg + 48) = of;
        if (name && m[1]) PutAddr(ip, port, name, Msg + 8, TRUE);
        else *(PULONG)(Msg + 8) = 0;
    }
    ExFreePool(k);
    return r;
}

/* ------------------------------------------------------------ options and names */
/* the options that are remembered and read back (TCP and the stack go their own way) */
static LONG OptSlot(LONG Level, LONG Opt)
{
    if (Level == 1) switch (Opt) { case 2: return 0; case 9: return 1; case 6: return 2; case 15: return 3; case 7: return 4; case 8: return 5; }
    if (Level == 6 && Opt == 1) return 6;           /* TCP_NODELAY */
    if (Level == 0 && Opt == 2) return 7;           /* IP_TTL */
    return -1;
}

static LONG SockOpt(P64_INET *S, LONG Level, LONG Opt, ULONGLONG Val, ULONGLONG LenPtr, BOOLEAN Get)
{
    LONG slot = OptSlot(Level, Opt);
    if (!Get) {
        /* LenPtr is the length itself here */
        if (Level == 1 && (Opt == 20 || Opt == 21)) {       /* SO_RCVTIMEO, SO_SNDTIMEO: a timeval */
            if (LenPtr < 16 || !P64UserRange(Val, 16, FALSE)) return -L_EINVAL;
            LONGLONG ns = ((PLONGLONG)Val)[0] * 1000000000LL + ((PLONGLONG)Val)[1] * 1000;
            if (Opt == 20) S->RcvTimeoNs = ns; else S->SndTimeoNs = ns;
            return 0;
        }
        if (slot >= 0 && LenPtr >= 4 && P64UserRange(Val, 4, FALSE)) S->Opt[slot] = *(PLONG)Val;
        return 0;                                   /* everything else: accepted */
    }
    if (!P64UserRange(LenPtr, 4, TRUE)) return -L_EFAULT;
    ULONG room = *(PULONG)LenPtr;
    LONGLONG v[2] = { 0, 0 };
    ULONG len = 4;
    if (Level == 1) {
        switch (Opt) {
        case 3: v[0] = S->Type; break;                          /* SO_TYPE */
        case 4: Refresh(S); v[0] = S->Error; S->Error = 0; break;   /* SO_ERROR */
        case 7: v[0] = S->Opt[4] ? S->Opt[4] : 65536; break;    /* SO_SNDBUF */
        case 8: v[0] = S->Opt[5] ? S->Opt[5] : 65536; break;    /* SO_RCVBUF */
        case 13: len = 8; break;                                /* SO_LINGER: off */
        case 20: case 21: {                                     /* SO_RCVTIMEO, SO_SNDTIMEO */
            LONGLONG ns = Opt == 20 ? S->RcvTimeoNs : S->SndTimeoNs;
            v[0] = ns / 1000000000LL; v[1] = (ns % 1000000000LL) / 1000; len = 16;
            break;
        }
        case 30: v[0] = S->State == I_LISTEN; break;            /* SO_ACCEPTCONN */
        case 38: v[0] = S->Type == SOCK_STREAM ? 6 : 17; break; /* SO_PROTOCOL */
        case 39: v[0] = 2; break;                               /* SO_DOMAIN: AF_INET */
        default: if (slot >= 0) v[0] = S->Opt[slot]; else return -L_ENOPROTOOPT;
        }
    } else if (Level == 6 || Level == 0) {
        if (slot >= 0) v[0] = S->Opt[slot] ? S->Opt[slot] : (slot == 7 ? 64 : 0);
        else if (Level == 6 && Opt == 2) v[0] = 1460;           /* TCP_MAXSEG */
        else return -L_ENOPROTOOPT;
    } else return -L_ENOPROTOOPT;
    ULONG c = MIN(room, len);
    if (c && !P64UserRange(Val, c, TRUE)) return -L_EFAULT;
    if (len == 4) { LONG i = (LONG)v[0]; memcpy((PVOID)Val, &i, c); }
    else memcpy((PVOID)Val, v, c);
    *(PULONG)LenPtr = len;
    return 0;
}

static LONG Name(P64_INET *S, ULONGLONG Addr, ULONGLONG LenPtr, BOOLEAN Peer)
{
    if (!P64UserRange(LenPtr, 4, TRUE)) return -L_EFAULT;
    Refresh(S);
    ULONG ip; USHORT port;
    if (Peer) {
        if (S->State != I_CONNECTED) return -L_ENOTCONN;
        ip = S->PeerIp; port = S->PeerPort;
    } else if (S->Tcp && S->State != I_FAILED) {
        NetTcpEndpoints(S->Tcp, &ip, &port, NULL, NULL);
    } else {
        ip = S->BindIp;
        port = S->BindPort;
        if (!ip && S->Type == SOCK_DGRAM && S->State == I_CONNECTED) ip = (S->PeerIp >> 24) == 127 ? 0x7F000001 : LocalIp();
    }
    PutAddr(ip, port, Addr, LenPtr, FALSE);
    return 0;
}

static LONG Shutdown(P64_INET *S, LONG How)
{
    if (How < 0 || How > 2) return -L_EINVAL;
    Refresh(S);
    if (S->Type == SOCK_STREAM && S->State != I_CONNECTED) return -L_ENOTCONN;
    if (How == 0 || How == 2) S->RdShut = TRUE;
    if ((How == 1 || How == 2) && !S->WrShut) {
        S->WrShut = TRUE;
        if (S->Tcp) NetTcpShutdownSend(S->Tcp);
    }
    P64WqWake(&S->Wq);
    return 0;
}

/* ------------------------------------------------------------ the calls */
LONGLONG P64InetSyscall(PP64_FILE F, ULONG Nr, ULONGLONG *A)
{
    P64_INET *s = F->Inet;
    switch (Nr) {
    case 49: return Bind(s, A[1], (ULONG)A[2]);
    case 50: return Listen(s);
    case 42: return Connect(F, s, A[1], (ULONG)A[2]);
    case 43: return Accept(F, s, A[1], A[2], 0);
    case 288: return Accept(F, s, A[1], A[2], (ULONG)A[3]);
    case 46: return SendMsg(F, s, A[1], (ULONG)A[2]);
    case 47: return RecvMsg(F, s, A[1], (ULONG)A[2]);
    case 44: case 45: {                                     /* sendto, recvfrom */
        ULONGLONG iov[2] = { A[1], A[2] };
        ULONGLONG msg[7] = { A[4], Nr == 44 ? A[5] : 0, (ULONG_PTR)iov, 1, 0, 0, 0 };
        if (Nr == 45 && A[4] && A[5] && P64UserRange(A[5], 4, TRUE)) msg[1] = *(PULONG)A[5];
        LONG r = Nr == 44 ? SendMsg(F, s, (ULONG_PTR)msg, (ULONG)A[3]) : RecvMsg(F, s, (ULONG_PTR)msg, (ULONG)A[3]);
        if (Nr == 45 && r >= 0 && A[4] && A[5] && P64UserRange(A[5], 4, TRUE)) *(PULONG)A[5] = (ULONG)msg[1];
        return r;
    }
    case 307: case 299: {                                   /* sendmmsg, recvmmsg: one at a time */
        if (!P64UserRange(A[1], A[2] * 64, TRUE)) return -L_EFAULT;
        LONG n = 0;
        for (ULONGLONG i = 0; i < A[2] && i < 1024; i++) {
            LONG r = Nr == 307 ? SendMsg(F, s, A[1] + i * 64, (ULONG)A[3]) : RecvMsg(F, s, A[1] + i * 64, (ULONG)A[3] | (n ? MSG_DONTWAIT : 0));
            if (r < 0) return n ? n : r;
            *(PULONG)(A[1] + i * 64 + 56) = (ULONG)r;
            n++;
        }
        return n;
    }
    case 48: return Shutdown(s, (LONG)A[1]);
    case 51: return Name(s, A[1], A[2], FALSE);
    case 52: return Name(s, A[1], A[2], TRUE);
    case 54: return SockOpt(s, (LONG)A[1], (LONG)A[2], A[3], A[4], FALSE);
    case 55: return SockOpt(s, (LONG)A[1], (LONG)A[2], A[3], A[4], TRUE);
    }
    return -L_ENOSYS;
}

/* ------------------------------------------------------------ /etc */
ULONG P64EtcText(CHAR Kind, PCHAR Out, ULONG Size)
{
    if (Kind == 'h') return (ULONG)_snprintf(Out, Size, "127.0.0.1\tlocalhost\n::1\tlocalhost ip6-localhost\n");
    NET_CONFIG c;
    NetQueryConfig(&c);
    ULONG n = (ULONG)_snprintf(Out, Size, "# made by ApexOS from the network's settings\n");
    for (int i = 0; i < 2; i++) {
        if (!c.Dns[i]) continue;
        CHAR a[16];
        NetFormatAddress(c.Dns[i], a);
        n += (ULONG)_snprintf(Out + n, Size - n, "nameserver %s\n", a);
    }
    if (!c.Dns[0] && !c.Dns[1] && c.Gateway) {
        CHAR a[16];
        NetFormatAddress(c.Gateway, a);
        n += (ULONG)_snprintf(Out + n, Size - n, "nameserver %s\n", a);
    }
    n += (ULONG)_snprintf(Out + n, Size - n, "options timeout:3 attempts:2\n");
    return n;
}
#endif
