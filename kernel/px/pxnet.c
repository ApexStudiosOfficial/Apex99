/*
 * pxnet.c - the POSIX subsystem's sockets (TCP over IPv4, on the kernel's TCP/IP
 * stack), name lookups, and poll/select.
 */
#include "pxp.h"

typedef struct _PX_SOCKET {
    PNET_SOCKET Tcp;
    BOOLEAN Connected;
    LONG Error;                         /* SO_ERROR */
    ULONG PeerAddress;                  /* host order */
    USHORT PeerPort;
} PX_SOCKET;

static ULONG Swap32(ULONG v) { return (v >> 24) | ((v >> 8) & 0xFF00) | ((v << 8) & 0xFF0000) | (v << 24); }
static USHORT Swap16(USHORT v) { return (USHORT)((v >> 8) | (v << 8)); }

static LONG PxStatusErrno(NTSTATUS St)
{
    switch (St) {
    case STATUS_CONNECTION_REFUSED: return -PX_ECONNREFUSED;
    case STATUS_CONNECTION_RESET: return -PX_ECONNRESET;
    case STATUS_HOST_UNREACHABLE: return -PX_EHOSTUNREACH;
    case STATUS_IO_TIMEOUT: case STATUS_TIMEOUT: return -PX_ETIMEDOUT;
    default: return -PX_ENETUNREACH;
    }
}

LONG PxpSocketRead(PX_FILE *F, PVOID Buf, ULONG Len)
{
    PX_SOCKET *s = F->Object;
    if (!s->Connected || !s->Tcp) return -PX_ENOTCONN;
    if (!Len) return 0;
    BOOLEAN nb = (F->Flags & 04000) != 0;
    ULONG got = 0;
    NTSTATUS st = NetTcpRecv(s->Tcp, Buf, Len, &got, nb ? 0 : 0x7FFFFFFF);
    if (st == STATUS_IO_TIMEOUT) return got ? (LONG)got : -PX_EAGAIN;
    if (!NT_SUCCESS(st)) return got ? (LONG)got : PxStatusErrno(st);
    return (LONG)got;
}

LONG PxpSocketWrite(PX_FILE *F, const VOID *Buf, ULONG Len)
{
    PX_SOCKET *s = F->Object;
    if (!s->Connected || !s->Tcp) return -PX_ENOTCONN;
    NTSTATUS st = NetTcpSend(s->Tcp, Buf, Len, 30000);
    if (!NT_SUCCESS(st)) return PxStatusErrno(st) == -PX_ETIMEDOUT ? -PX_EAGAIN : -PX_EPIPE;
    return (LONG)Len;
}

VOID PxpSocketClose(PX_FILE *F)
{
    PX_SOCKET *s = F->Object;
    if (!s) return;
    if (s->Tcp) NetTcpClose(s->Tcp);
    ExFreePool(s);
    F->Object = NULL;
}

ULONG PxpSocketPoll(PX_FILE *F, ULONG Events)
{
    PX_SOCKET *s = F->Object;
    ULONG r = 0;
    if (!s) return 0x8;                                 /* POLLERR */
    if (!s->Connected) return s->Error ? 0x8 | 0x10 : 0;   /* POLLERR | POLLHUP after a failed connect */
    if ((Events & 1) && NetTcpReadable(s->Tcp)) r |= 1;    /* POLLIN */
    if (Events & 4) r |= 4;                             /* POLLOUT */
    return r;
}

static PX_SOCKET *SocketOf(PPX_PROCESS P, LONG Fd, PX_FILE **Out)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    *Out = f;
    if (!f) return NULL;
    if (f->Type != FD_SOCKET) { PxpRelease(f); *Out = NULL; return NULL; }
    return f->Object;
}

static LONG PxSocket(PPX_PROCESS P, LONG Domain, LONG Type, LONG Protocol)
{
    if (Domain != 2) return -PX_EAFNOSUPPORT;           /* AF_INET only */
    LONG base = Type & 0xF;
    if (base != 1) return -PX_EPROTONOSUPPORT;          /* SOCK_STREAM only */
    UNREFERENCED_PARAMETER(Protocol);
    PX_FILE *f = ExAllocatePoolZero(NonPagedPool, sizeof(PX_FILE), 'lfxP');
    PX_SOCKET *s = ExAllocatePoolZero(NonPagedPool, sizeof(PX_SOCKET), 'ksxP');
    if (!f || !s) { if (f) ExFreePool(f); if (s) ExFreePool(s); return -PX_ENOMEM; }
    f->Type = FD_SOCKET;
    f->Refs = 1;
    f->Object = s;
    f->Readable = f->Writable = TRUE;
    if (Type & 04000) f->Flags |= 04000;                /* SOCK_NONBLOCK */
    LONG fd = PxpAllocFd(P, f, 0, (Type & 02000000) != 0);
    if (fd < 0) PxpRelease(f);
    return fd;
}

static LONG PxConnect(PPX_PROCESS P, LONG Fd, PUCHAR Addr, LONG Len)
{
    PX_FILE *f;
    PX_SOCKET *s = SocketOf(P, Fd, &f);
    if (!s) return -PX_ENOTSOCK;
    LONG r = 0;
    if (Len < 8 || *(PUSHORT)Addr != 2) r = -PX_EAFNOSUPPORT;
    else if (s->Connected) r = -PX_EISCONN;
    else {
        USHORT port = Swap16(*(PUSHORT)(Addr + 2));
        ULONG ip = Swap32(*(PULONG)(Addr + 4));
        /* connecting takes a moment even for a non-blocking socket; it's done here, before returning */
        NTSTATUS st = NetTcpConnect(ip, port, 15000, &s->Tcp);
        if (NT_SUCCESS(st)) { s->Connected = TRUE; s->PeerAddress = ip; s->PeerPort = port; }
        else { s->Error = -PxStatusErrno(st); r = PxStatusErrno(st); }
    }
    PxpRelease(f);
    return r;
}

static LONG PxSockOpt(PPX_PROCESS P, LONG Fd, LONG Level, LONG Name, PVOID Val, PLONG Len, BOOLEAN Get)
{
    PX_FILE *f;
    PX_SOCKET *s = SocketOf(P, Fd, &f);
    if (!s) return -PX_ENOTSOCK;
    if (Get) {
        LONG v = 0;
        if (Level == 1 && Name == 4) { v = s->Error; s->Error = 0; }     /* SOL_SOCKET, SO_ERROR */
        else if (Level == 1 && (Name == 7 || Name == 8)) v = 65536;     /* SO_SNDBUF, SO_RCVBUF */
        if (Val && Len && *Len >= 4) { *(PLONG)Val = v; *Len = 4; }
    }
    PxpRelease(f);
    return 0;
}

static LONG PxName(PPX_PROCESS P, LONG Fd, PUCHAR Addr, PLONG Len, BOOLEAN Peer)
{
    PX_FILE *f;
    PX_SOCKET *s = SocketOf(P, Fd, &f);
    if (!s) return -PX_ENOTSOCK;
    UCHAR sa[16];
    memset(sa, 0, sizeof(sa));
    *(PUSHORT)sa = 2;
    if (Peer) {
        if (!s->Connected) { PxpRelease(f); return -PX_ENOTCONN; }
        *(PUSHORT)(sa + 2) = Swap16(s->PeerPort);
        *(PULONG)(sa + 4) = Swap32(s->PeerAddress);
    } else {
        NET_CONFIG c;
        NetQueryConfig(&c);
        *(PULONG)(sa + 4) = Swap32(c.Address);
    }
    if (Len) { ULONG n = MIN((ULONG)*Len, 16u); memcpy(Addr, sa, n); *Len = 16; }
    PxpRelease(f);
    return 0;
}

/* ------------------------------------------------------------ poll and select */
static ULONG PxReady(PPX_PROCESS P, LONG Fd, ULONG Events)
{
    PX_FILE *f = PxpGetFile(P, Fd);
    if (!f) return 0x20;                                /* POLLNVAL */
    ULONG r = f->Type == FD_SOCKET ? PxpSocketPoll(f, Events) : (Events & (1 | 4));
    PxpRelease(f);
    return r;
}

static LONG PxPoll(PPX_PROCESS P, PUCHAR Fds, ULONG Count, LONGLONG TimeoutMs)
{
    ULONGLONG until = KeQueryTickCount() + (TimeoutMs < 0 ? 0 : (ULONGLONG)TimeoutMs);
    for (;;) {
        LONG n = 0;
        for (ULONG i = 0; i < Count; i++) {
            PUCHAR e = Fds + i * 8;
            LONG fd = *(PLONG)e;
            USHORT ev = *(PUSHORT)(e + 4);
            USHORT re = 0;
            if (fd >= 0) re = (USHORT)PxReady(P, fd, ev | 0x18);
            *(PUSHORT)(e + 6) = re;
            if (re) n++;
        }
        if (n || (TimeoutMs >= 0 && KeQueryTickCount() >= until)) return n;
        if (P->Exiting) return -PX_EINTR;
        KeSleepMs(4);
    }
}

static LONG PxSelect(PPX_PROCESS P, LONG Nfds, PULONG Rd, PULONG Wr, PULONG Ex, LONGLONG TimeoutUs)
{
    ULONG words = (ULONG)(Nfds + 31) / 32;
    ULONG rin[32], win[32];
    if (words > 32) words = 32;
    for (ULONG i = 0; i < words; i++) { rin[i] = Rd ? Rd[i] : 0; win[i] = Wr ? Wr[i] : 0; }
    ULONGLONG until = KeQueryTickCount() + (TimeoutUs < 0 ? 0 : (ULONGLONG)(TimeoutUs / 1000));
    for (;;) {
        LONG n = 0;
        for (ULONG i = 0; i < words; i++) { if (Rd) Rd[i] = 0; if (Wr) Wr[i] = 0; if (Ex) Ex[i] = 0; }
        for (LONG fd = 0; fd < Nfds && fd < (LONG)words * 32; fd++) {
            ULONG bit = 1u << (fd & 31), w = (ULONG)fd >> 5;
            ULONG want = ((rin[w] & bit) ? 1 : 0) | ((win[w] & bit) ? 4 : 0);
            if (!want) continue;
            ULONG r = PxReady(P, fd, want);
            if ((r & (1 | 0x18)) && (rin[w] & bit) && Rd) { Rd[w] |= bit; n++; }
            if ((r & 4) && (win[w] & bit) && Wr) { Wr[w] |= bit; n++; }
        }
        if (n || (TimeoutUs >= 0 && KeQueryTickCount() >= until)) return n;
        if (P->Exiting) return -PX_EINTR;
        KeSleepMs(4);
    }
}

/* ------------------------------------------------------------ the calls */
static LONG PxSocketCall(PPX_PROCESS P, LONG Call, PLONG a)
{
    switch (Call) {
    case 1: return PxSocket(P, a[0], a[1], a[2]);
    case 3: return PxConnect(P, a[0], (PUCHAR)a[1], a[2]);
    case 2: case 4: case 5: case 18: return -PX_EOPNOTSUPP;   /* bind, listen, accept: no servers */
    case 6: return PxName(P, a[0], (PUCHAR)a[1], (PLONG)a[2], FALSE);
    case 7: return PxName(P, a[0], (PUCHAR)a[1], (PLONG)a[2], TRUE);
    case 9: case 11: {                                  /* send, sendto */
        PX_FILE *f;
        if (!SocketOf(P, a[0], &f)) return -PX_ENOTSOCK;
        LONG r = PxpSocketWrite(f, (PVOID)a[1], (ULONG)a[2]);
        PxpRelease(f);
        return r;
    }
    case 10: case 12: {                                 /* recv, recvfrom */
        PX_FILE *f;
        if (!SocketOf(P, a[0], &f)) return -PX_ENOTSOCK;
        ULONG saved = f->Flags;
        if (a[3] & 0x40) f->Flags |= 04000;             /* MSG_DONTWAIT */
        LONG r = PxpSocketRead(f, (PVOID)a[1], (ULONG)a[2]);
        f->Flags = saved;
        PxpRelease(f);
        return r;
    }
    case 13: {                                          /* shutdown */
        PX_FILE *f;
        PX_SOCKET *s = SocketOf(P, a[0], &f);
        if (!s) return -PX_ENOTSOCK;
        PxpRelease(f);
        return 0;
    }
    case 14: return PxSockOpt(P, a[0], a[1], a[2], (PVOID)a[3], NULL, FALSE);     /* setsockopt */
    case 15: return PxSockOpt(P, a[0], a[1], a[2], (PVOID)a[3], (PLONG)a[4], TRUE);   /* getsockopt */
    case 16: case 17: {                                 /* sendmsg, recvmsg: one buffer at a time */
        PULONG msg = (PULONG)a[1];
        PULONG iov = (PULONG)msg[2];
        ULONG n = msg[3];
        LONG total = 0;
        for (ULONG i = 0; i < n; i++) {
            LONG args[4] = { a[0], (LONG)iov[i * 2], (LONG)iov[i * 2 + 1], a[2] };
            LONG r = PxSocketCall(P, Call == 16 ? 9 : 10, args);
            if (r < 0) return total ? total : r;
            total += r;
            if ((ULONG)r < iov[i * 2 + 1]) break;
        }
        return total;
    }
    }
    return -PX_EINVAL;
}

LONG PxpNetSyscall(PPX_PROCESS P, PX_FRAME *f, BOOLEAN *Handled)
{
    *Handled = TRUE;
    LONG args[6] = { f->Ebx, f->Ecx, f->Edx, f->Esi, f->Edi, f->Ebp };
    switch (f->Eax) {
    case 102: return PxSocketCall(P, f->Ebx, (PLONG)f->Ecx);         /* socketcall */
    case 359: return PxSocketCall(P, 1, args);
    case 360: return -PX_EOPNOTSUPP;                                 /* socketpair */
    case 361: return PxSocketCall(P, 2, args);
    case 362: return PxSocketCall(P, 3, args);
    case 363: return PxSocketCall(P, 4, args);
    case 364: return PxSocketCall(P, 18, args);
    case 365: return PxSocketCall(P, 15, args);
    case 366: return PxSocketCall(P, 14, args);
    case 367: return PxSocketCall(P, 6, args);
    case 368: return PxSocketCall(P, 7, args);
    case 369: return PxSocketCall(P, 11, args);
    case 370: return PxSocketCall(P, 16, args);
    case 371: return PxSocketCall(P, 12, args);
    case 372: return PxSocketCall(P, 17, args);
    case 373: return PxSocketCall(P, 13, args);
    case 168: return PxPoll(P, (PUCHAR)f->Ebx, (ULONG)f->Ecx, f->Edx);   /* poll */
    case 309: case 414: {                               /* ppoll, ppoll_time64 */
        LONGLONG ms = -1;
        if (f->Edx) {
            if (f->Eax == 309) { PLONG ts = (PLONG)f->Edx; ms = (LONGLONG)ts[0] * 1000 + ts[1] / 1000000; }
            else { PLONGLONG ts = (PLONGLONG)f->Edx; ms = ts[0] * 1000 + ts[1] / 1000000; }
        }
        return PxPoll(P, (PUCHAR)f->Ebx, (ULONG)f->Ecx, ms);
    }
    case 142: {                                         /* _newselect */
        LONGLONG us = -1;
        if (f->Edi) { PLONG tv = (PLONG)f->Edi; us = (LONGLONG)tv[0] * 1000000 + tv[1]; }
        return PxSelect(P, f->Ebx, (PULONG)f->Ecx, (PULONG)f->Edx, (PULONG)f->Esi, us);
    }
    case 308: case 413: {                               /* pselect6, pselect6_time64 */
        LONGLONG us = -1;
        if (f->Edi) {
            if (f->Eax == 308) { PLONG ts = (PLONG)f->Edi; us = (LONGLONG)ts[0] * 1000000 + ts[1] / 1000; }
            else { PLONGLONG ts = (PLONGLONG)f->Edi; us = ts[0] * 1000000 + ts[1] / 1000; }
        }
        return PxSelect(P, f->Ebx, (PULONG)f->Ecx, (PULONG)f->Edx, (PULONG)f->Esi, us);
    }
    case 0x7A01: {                                      /* ApexOS: resolve a host name (host, &address) */
        ULONG ip;
        PCSTR host = (PCSTR)f->Ebx;
        NTSTATUS st = NetParseAddress(host, &ip) ? STATUS_SUCCESS : NetResolve(host, &ip, 8000);
        if (!NT_SUCCESS(st)) return -PX_ENOENT;
        *(PULONG)f->Ecx = Swap32(ip);
        return 0;
    }
    }
    *Handled = FALSE;
    return 0;
}
