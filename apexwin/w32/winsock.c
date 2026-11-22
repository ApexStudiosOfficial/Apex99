/*
 * winsock.c - wsock32 and ws2_32 for Windows programs, on ApexOS's TCP/IP.
 *
 * What the stack has: TCP connections out, and name lookups. So stream sockets connect,
 * send and receive (blocking, non-blocking, select and WSAAsyncSelect); datagram sockets
 * and listening are refused with the proper error, which programs handle.
 *
 * The ws2_32_ functions are the real ones; wsock32 (same ordinals) calls them.
 */
#include "w32.h"

#define INVALID_SOCKET  (~0u)
#define SOCKET_ERROR    (-1)
#define AF_INET         2
#define SOCK_STREAM     1
#define SOCK_DGRAM      2
#define IPPROTO_TCP     6
#define FIONBIO         0x8004667E
#define FIONREAD        0x4004667F
#define SOL_SOCKET      0xFFFF
#define MSG_PEEK        2
#define FD_READ         0x01
#define FD_WRITE        0x02
#define FD_OOB          0x04
#define FD_ACCEPT       0x08
#define FD_CONNECT      0x10
#define FD_CLOSE        0x20
#define WSAEINTR        10004
#define WSAEBADF        10009
#define WSAEFAULT       10014
#define WSAEINVAL       10022
#define WSAEMFILE       10024
#define WSAEWOULDBLOCK  10035
#define WSAEINPROGRESS  10036
#define WSAEALREADY     10037
#define WSAENOTSOCK     10038
#define WSAEMSGSIZE     10040
#define WSAEPROTONOSUPPORT 10043
#define WSAESOCKTNOSUPPORT 10044
#define WSAEOPNOTSUPP   10045
#define WSAEAFNOSUPPORT 10047
#define WSAEADDRINUSE   10048
#define WSAENETDOWN     10050
#define WSAECONNABORTED 10053
#define WSAECONNRESET   10054
#define WSAEISCONN      10056
#define WSAENOTCONN     10057
#define WSAETIMEDOUT    10060
#define WSAECONNREFUSED 10061
#define WSAEHOSTUNREACH 10065
#define WSANOTINITIALISED 10093
#define WSAHOST_NOT_FOUND 11001
#define WSANO_DATA      11004

typedef UINT_PTR SOCKET;
typedef struct { USHORT sin_family; USHORT sin_port; ULONG sin_addr; CHAR sin_zero[8]; } SOCKADDR_IN;
typedef struct { USHORT sa_family; CHAR sa_data[14]; } SOCKADDR;
typedef struct { UINT fd_count; SOCKET fd_array[64]; } FD_SET;
typedef struct { LONG tv_sec, tv_usec; } TIMEVAL;
typedef struct { PCHAR h_name; PCHAR *h_aliases; SHORT h_addrtype, h_length; PCHAR *h_addr_list; } HOSTENT;
typedef struct { PCHAR s_name; PCHAR *s_aliases; SHORT s_port; PCHAR s_proto; } SERVENT;
typedef struct { PCHAR p_name; PCHAR *p_aliases; SHORT p_proto; } PROTOENT;
typedef struct { WORD wVersion, wHighVersion; CHAR szDescription[257], szSystemStatus[129]; USHORT iMaxSockets, iMaxUdpDg; PCHAR lpVendorInfo; } WSADATA;

enum { SK_FREE, SK_NEW, SK_CONNECTING, SK_CONNECTED, SK_FAILED, SK_CLOSED };
#define SOCK_MAX 128
#define SOCK_BASE 0x100
typedef struct {
    UCHAR State;
    ULONG Pid;
    PNET_SOCKET Tcp;
    BOOLEAN NonBlocking;
    int Error;                          /* a failed connect's error */
    ULONG Addr;                         /* network order */
    USHORT Port;                        /* network order */
    UCHAR Peek[2048];                   /* MSG_PEEK: read ahead, given out first */
    ULONG PeekLen;
    BOOLEAN Eof;
    HWND AsyncWnd;
    UINT AsyncMsg;
    LONG AsyncEvents;
    LONG Notified;                      /* FD_ bits posted and not yet re-armed */
    HANDLE EventObj;                    /* WSAEventSelect */
    LONG Pending;                       /* WSAEnumNetworkEvents: what happened */
} WSOCK;
static WSOCK *Socks;                    /* SOCK_MAX of them, from the pool on first use (they were 270 KB of the kernel image) */
static BOOLEAN SocksZeroed;
static FAST_MUTEX SockLock;
static BOOLEAN SockReady, PollerStarted;

static VOID SetErr(int e) { W32SetLastError((DWORD)e); }
int WINAPI ws2_32_WSAGetLastError(VOID) { return (int)W32GetLastError(); }
VOID WINAPI ws2_32_WSASetLastError(int e) { SetErr(e); }

static WSOCK *S(SOCKET s)
{
    if (!Socks || s < SOCK_BASE || s >= SOCK_BASE + SOCK_MAX) { SetErr(WSAENOTSOCK); return NULL; }
    WSOCK *k = &Socks[s - SOCK_BASE];
    if (k->State == SK_FREE) { SetErr(WSAENOTSOCK); return NULL; }
    return k;
}
static SOCKET Handle(WSOCK *k) { return (SOCKET)(k - Socks) + SOCK_BASE; }

static VOID PostEvent(WSOCK *k, LONG Ev, int Err)
{
    if (k->AsyncWnd && (k->AsyncEvents & Ev) && !(k->Notified & Ev)) {
        k->Notified |= Ev;
        user32_PostMessageW(k->AsyncWnd, k->AsyncMsg, (WPARAM)Handle(k), MAKELPARAM(Ev, Err));
    }
    if (k->EventObj && (k->AsyncEvents & Ev)) {
        k->Pending |= Ev;
        BOOL WINAPI kernel32_SetEvent(HANDLE);
        kernel32_SetEvent(k->EventObj);
    }
}

static BOOLEAN Readable(WSOCK *k)
{
    if (k->PeekLen || k->Eof) return TRUE;
    if (k->State == SK_CLOSED || k->State == SK_FAILED) return TRUE;
    return k->State == SK_CONNECTED && k->Tcp && NetTcpReadable(k->Tcp);
}

/* the sockets of programs that asked to be told: FD_READ and FD_CLOSE as data arrives */
static VOID Poller(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        KeSleepMs(20);
        for (int i = 0; i < SOCK_MAX && Socks; i++) {
            WSOCK *k = &Socks[i];
            if (k->State != SK_CONNECTED || !(k->AsyncWnd || k->EventObj)) continue;
            if (Readable(k)) {
                /* closed or data: a zero-byte peek tells which only on receive; report read, then close */
                PostEvent(k, FD_READ, 0);
            }
        }
    }
}
static VOID StartPoller(VOID)
{
    if (PollerStarted) return;
    PollerStarted = TRUE;
    PsCreateSystemThread(NULL, Poller, NULL, 8, "Winsock");
}

/* ------------------------------------------------------------ setup */
int WINAPI ws2_32_WSAStartup(WORD Ver, WSADATA *d)
{
    if (!SockReady) { ExInitializeFastMutex(&SockLock); SockReady = TRUE; }
    if (d) {
        memset(d, 0, sizeof(*d));
        d->wVersion = Ver > 0x0202 ? 0x0202 : Ver;
        d->wHighVersion = 0x0202;
        strcpy(d->szDescription, "ApexOS Sockets 2.2");
        strcpy(d->szSystemStatus, "Running");
        d->iMaxSockets = SOCK_MAX;
        d->iMaxUdpDg = 0;
    }
    return 0;
}
int WINAPI ws2_32_WSACleanup(VOID) { return 0; }

SOCKET WINAPI ws2_32_socket(int af, int type, int proto)
{
    if (!SockReady) { ExInitializeFastMutex(&SockLock); SockReady = TRUE; }
    if (!Socks) Socks = ExAllocatePoolWithTag(NonPagedPool, sizeof(WSOCK) * SOCK_MAX, 'kcoS');
    if (!Socks) { SetErr(WSAEMFILE); return INVALID_SOCKET; }
    if (Socks && !SocksZeroed) { memset(Socks, 0, sizeof(WSOCK) * SOCK_MAX); SocksZeroed = TRUE; }
    if (af != AF_INET) { SetErr(WSAEAFNOSUPPORT); return INVALID_SOCKET; }
    if (type != SOCK_STREAM) { SetErr(WSAESOCKTNOSUPPORT); return INVALID_SOCKET; }
    if (proto && proto != IPPROTO_TCP) { SetErr(WSAEPROTONOSUPPORT); return INVALID_SOCKET; }
    ExAcquireFastMutex(&SockLock);
    for (int i = 0; i < SOCK_MAX; i++) {
        if (Socks[i].State != SK_FREE) continue;
        memset(&Socks[i], 0, sizeof(WSOCK));
        Socks[i].State = SK_NEW;
        PW32_PROCESS P = W32CurrentProcess();
        Socks[i].Pid = P ? P->Pid : 0;
        ExReleaseFastMutex(&SockLock);
        return Handle(&Socks[i]);
    }
    ExReleaseFastMutex(&SockLock);
    SetErr(WSAEMFILE);
    return INVALID_SOCKET;
}
SOCKET WINAPI ws2_32_WSASocketA(int af, int type, int proto, PVOID info, UINT g, DWORD f) { UNREFERENCED_PARAMETER(info); UNREFERENCED_PARAMETER(g); UNREFERENCED_PARAMETER(f); return ws2_32_socket(af, type, proto); }
SOCKET WINAPI ws2_32_WSASocketW(int af, int type, int proto, PVOID info, UINT g, DWORD f) { return ws2_32_WSASocketA(af, type, proto, info, g, f); }

int WINAPI ws2_32_closesocket(SOCKET s)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    ExAcquireFastMutex(&SockLock);
    PNET_SOCKET t = k->Tcp;
    k->Tcp = NULL;
    BOOLEAN connecting = k->State == SK_CONNECTING;
    k->State = connecting ? SK_CLOSED : SK_FREE;    /* a connect in progress frees it when done */
    k->AsyncWnd = NULL;
    k->EventObj = NULL;
    ExReleaseFastMutex(&SockLock);
    if (t) NetTcpClose(t);
    return 0;
}

/* ------------------------------------------------------------ connecting */
typedef struct { WSOCK *K; ULONG Addr; USHORT Port; } CONNRQ;
static NTSTATUS ConnectNow(WSOCK *k, ULONG Addr, USHORT Port, int *Err)
{
    PNET_SOCKET t = NULL;
    NTSTATUS st = NetTcpConnect(Addr, Port, 20000, &t);
    if (NT_SUCCESS(st)) { *Err = 0; k->Tcp = t; return st; }
    *Err = st == STATUS_IO_TIMEOUT ? WSAETIMEDOUT : st == STATUS_CONNECTION_REFUSED ? WSAECONNREFUSED : WSAEHOSTUNREACH;
    return st;
}
static VOID ConnectWorker(PVOID Ctx)
{
    CONNRQ *r = Ctx;
    WSOCK *k = r->K;
    int err;
    PNET_SOCKET t = NULL;
    NTSTATUS st = NetTcpConnect(r->Addr, r->Port, 20000, &t);
    err = NT_SUCCESS(st) ? 0 : st == STATUS_IO_TIMEOUT ? WSAETIMEDOUT : st == STATUS_CONNECTION_REFUSED ? WSAECONNREFUSED : WSAEHOSTUNREACH;
    ExAcquireFastMutex(&SockLock);
    if (k->State == SK_CLOSED) {
        /* closed while connecting */
        k->State = SK_FREE;
        ExReleaseFastMutex(&SockLock);
        if (t) NetTcpClose(t);
    } else {
        k->Tcp = t;
        k->Error = err;
        k->State = err ? SK_FAILED : SK_CONNECTED;
        ExReleaseFastMutex(&SockLock);
        PostEvent(k, FD_CONNECT, err);
        if (!err) PostEvent(k, FD_WRITE, 0);
    }
    ExFreePool(r);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

int WINAPI ws2_32_connect(SOCKET s, const SOCKADDR *a, int len)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if (!a || len < (int)sizeof(SOCKADDR_IN)) { SetErr(WSAEFAULT); return SOCKET_ERROR; }
    const SOCKADDR_IN *in = (const SOCKADDR_IN *)a;
    if (in->sin_family != AF_INET) { SetErr(WSAEAFNOSUPPORT); return SOCKET_ERROR; }
    if (k->State == SK_CONNECTED) { SetErr(WSAEISCONN); return SOCKET_ERROR; }
    if (k->State == SK_CONNECTING) { SetErr(WSAEALREADY); return SOCKET_ERROR; }
    ULONG addr = in->sin_addr;
    USHORT port = (USHORT)((in->sin_port >> 8) | (in->sin_port << 8));
    k->Addr = addr;
    k->Port = in->sin_port;
    /* the stack takes addresses in host order */
    ULONG host = ((addr & 0xFF) << 24) | ((addr & 0xFF00) << 8) | ((addr >> 8) & 0xFF00) | (addr >> 24);
    if (k->NonBlocking || k->AsyncWnd || k->EventObj) {
        CONNRQ *r = ExAllocatePoolZero(NonPagedPool, sizeof(CONNRQ), 'kS23');
        if (!r) { SetErr(WSAENETDOWN); return SOCKET_ERROR; }
        r->K = k; r->Addr = host; r->Port = port;
        k->State = SK_CONNECTING;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, ConnectWorker, r, 8, "Winsock connect"))) { ExFreePool(r); k->State = SK_NEW; SetErr(WSAENETDOWN); return SOCKET_ERROR; }
        SetErr(WSAEWOULDBLOCK);
        return SOCKET_ERROR;
    }
    int err;
    k->State = SK_CONNECTING;
    ConnectNow(k, host, port, &err);
    if (err) { k->State = SK_FAILED; k->Error = err; SetErr(err); return SOCKET_ERROR; }
    k->State = SK_CONNECTED;
    return 0;
}
int WINAPI ws2_32_WSAConnect(SOCKET s, const SOCKADDR *a, int len, PVOID c, PVOID e, PVOID q, PVOID g)
{
    UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(e); UNREFERENCED_PARAMETER(q); UNREFERENCED_PARAMETER(g);
    return ws2_32_connect(s, a, len);
}

int WINAPI ws2_32_bind(SOCKET s, const SOCKADDR *a, int len) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(len); return S(s) ? 0 : SOCKET_ERROR; }
int WINAPI ws2_32_listen(SOCKET s, int n) { UNREFERENCED_PARAMETER(n); if (!S(s)) return SOCKET_ERROR; SetErr(WSAEOPNOTSUPP); return SOCKET_ERROR; }
SOCKET WINAPI ws2_32_accept(SOCKET s, SOCKADDR *a, int *len) { UNREFERENCED_PARAMETER(a); UNREFERENCED_PARAMETER(len); if (!S(s)) return INVALID_SOCKET; SetErr(WSAEOPNOTSUPP); return INVALID_SOCKET; }
int WINAPI ws2_32_shutdown(SOCKET s, int how) { UNREFERENCED_PARAMETER(how); return S(s) ? 0 : SOCKET_ERROR; }

/* ------------------------------------------------------------ data */
int WINAPI ws2_32_send(SOCKET s, const CHAR *buf, int len, int flags)
{
    UNREFERENCED_PARAMETER(flags);
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if (k->State == SK_CONNECTING) { SetErr(WSAEWOULDBLOCK); return SOCKET_ERROR; }
    if (k->State != SK_CONNECTED || !k->Tcp) { SetErr(WSAENOTCONN); return SOCKET_ERROR; }
    if (len <= 0) return 0;
    NTSTATUS st = NetTcpSend(k->Tcp, buf, (ULONG)len, 30000);
    if (!NT_SUCCESS(st)) { SetErr(WSAECONNRESET); return SOCKET_ERROR; }
    return len;
}

int WINAPI ws2_32_recv(SOCKET s, CHAR *buf, int len, int flags)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if (k->State == SK_CONNECTING) { SetErr(WSAEWOULDBLOCK); return SOCKET_ERROR; }
    if (k->State == SK_FAILED) { SetErr(k->Error ? k->Error : WSAENOTCONN); return SOCKET_ERROR; }
    if (k->State != SK_CONNECTED || !k->Tcp) { SetErr(WSAENOTCONN); return SOCKET_ERROR; }
    if (len <= 0) return 0;
    k->Notified &= ~FD_READ;            /* the next data is worth another FD_READ */
    /* what a peek read ahead */
    if (!k->PeekLen && !k->Eof) {
        if ((k->NonBlocking || k->AsyncWnd || k->EventObj) && !NetTcpReadable(k->Tcp)) { SetErr(WSAEWOULDBLOCK); return SOCKET_ERROR; }
        ULONG got = 0;
        NTSTATUS st = NetTcpRecv(k->Tcp, k->Peek, sizeof(k->Peek), &got, 0x7FFFFFFF);
        if (!NT_SUCCESS(st)) { SetErr(WSAECONNRESET); return SOCKET_ERROR; }
        if (!got) k->Eof = TRUE;
        k->PeekLen = got;
    }
    if (!k->PeekLen) {
        /* the other side closed: tell an async program once */
        PostEvent(k, FD_CLOSE, 0);
        return 0;
    }
    ULONG n = MIN((ULONG)len, k->PeekLen);
    memcpy(buf, k->Peek, n);
    if (!(flags & MSG_PEEK)) {
        memmove(k->Peek, k->Peek + n, k->PeekLen - n);
        k->PeekLen -= n;
    }
    return (int)n;
}

typedef struct { ULONG len; PCHAR buf; } WSABUF;
int WINAPI ws2_32_WSASend(SOCKET s, WSABUF *b, DWORD n, LPDWORD sent, DWORD flags, PVOID ov, PVOID cr)
{
    UNREFERENCED_PARAMETER(ov); UNREFERENCED_PARAMETER(cr);
    DWORD total = 0;
    for (DWORD i = 0; i < n; i++) {
        int r = ws2_32_send(s, b[i].buf, (int)b[i].len, (int)flags);
        if (r < 0) return SOCKET_ERROR;
        total += (DWORD)r;
    }
    if (sent) *sent = total;
    return 0;
}
int WINAPI ws2_32_WSARecv(SOCKET s, WSABUF *b, DWORD n, LPDWORD got, LPDWORD flags, PVOID ov, PVOID cr)
{
    UNREFERENCED_PARAMETER(ov); UNREFERENCED_PARAMETER(cr);
    if (!n) return 0;
    int r = ws2_32_recv(s, b[0].buf, (int)b[0].len, flags ? (int)*flags : 0);
    if (r < 0) return SOCKET_ERROR;
    if (got) *got = (DWORD)r;
    return 0;
}
int WINAPI ws2_32_sendto(SOCKET s, const CHAR *buf, int len, int flags, const SOCKADDR *to, int tl) { UNREFERENCED_PARAMETER(to); UNREFERENCED_PARAMETER(tl); return ws2_32_send(s, buf, len, flags); }
int WINAPI ws2_32_recvfrom(SOCKET s, CHAR *buf, int len, int flags, SOCKADDR *from, int *fl) { UNREFERENCED_PARAMETER(from); UNREFERENCED_PARAMETER(fl); return ws2_32_recv(s, buf, len, flags); }

/* ------------------------------------------------------------ waiting */
int WINAPI ws2_32___WSAFDIsSet(SOCKET s, FD_SET *set)
{
    for (UINT i = 0; set && i < set->fd_count; i++) if (set->fd_array[i] == s) return 1;
    return 0;
}

int WINAPI ws2_32_select(int nfds, FD_SET *r, FD_SET *w, FD_SET *e, const TIMEVAL *tv)
{
    UNREFERENCED_PARAMETER(nfds);
    ULONG timeout = tv ? (ULONG)(tv->tv_sec * 1000 + tv->tv_usec / 1000) : 0xFFFFFFFF;
    ULONGLONG start = KeQueryTickCount();
    FD_SET in[3];
    FD_SET *sets[3] = { r, w, e };
    for (int i = 0; i < 3; i++) { if (sets[i]) in[i] = *sets[i]; else in[i].fd_count = 0; }
    for (;;) {
        int ready = 0;
        FD_SET out[3];
        for (int i = 0; i < 3; i++) {
            out[i].fd_count = 0;
            for (UINT j = 0; j < in[i].fd_count && j < 64; j++) {
                WSOCK *k = S(in[i].fd_array[j]);
                if (!k) { SetErr(WSAENOTSOCK); return SOCKET_ERROR; }
                BOOLEAN yes = i == 0 ? Readable(k) : i == 1 ? k->State == SK_CONNECTED : k->State == SK_FAILED;
                if (yes) { out[i].fd_array[out[i].fd_count++] = in[i].fd_array[j]; ready++; }
            }
        }
        if (ready || (timeout != 0xFFFFFFFF && KeQueryTickCount() - start >= timeout)) {
            for (int i = 0; i < 3; i++) if (sets[i]) *sets[i] = out[i];
            return ready;
        }
        KeSleepMs(10);
        W32CheckExit();
    }
}

int WINAPI ws2_32_ioctlsocket(SOCKET s, LONG cmd, PULONG arg)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if ((ULONG)cmd == FIONBIO) { k->NonBlocking = arg && *arg; return 0; }
    if ((ULONG)cmd == FIONREAD) {
        if (arg) *arg = k->PeekLen ? k->PeekLen : (k->Tcp && NetTcpReadable(k->Tcp) ? 1 : 0);
        return 0;
    }
    SetErr(WSAEINVAL);
    return SOCKET_ERROR;
}

int WINAPI ws2_32_WSAAsyncSelect(SOCKET s, HWND h, UINT Msg, LONG Events)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    k->AsyncWnd = Events ? h : NULL;
    k->AsyncMsg = Msg;
    k->AsyncEvents = Events;
    k->Notified = 0;
    k->NonBlocking = TRUE;
    StartPoller();
    if (k->State == SK_CONNECTED) PostEvent(k, FD_WRITE, 0);
    return 0;
}
int WINAPI ws2_32_WSAEventSelect(SOCKET s, HANDLE ev, LONG Events)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    k->EventObj = Events ? ev : NULL;
    k->AsyncEvents = Events;
    k->NonBlocking = TRUE;
    StartPoller();
    if (k->State == SK_CONNECTED) PostEvent(k, FD_WRITE, 0);
    return 0;
}
typedef struct { LONG lNetworkEvents; int iErrorCode[10]; } WSANETWORKEVENTS;
int WINAPI ws2_32_WSAEnumNetworkEvents(SOCKET s, HANDLE ev, WSANETWORKEVENTS *out)
{
    WSOCK *k = S(s);
    if (!k || !out) return SOCKET_ERROR;
    memset(out, 0, sizeof(*out));
    out->lNetworkEvents = k->Pending;
    if (k->Pending & FD_CONNECT) out->iErrorCode[4] = k->Error;
    k->Pending = 0;
    if (ev) { BOOL WINAPI kernel32_ResetEvent(HANDLE); kernel32_ResetEvent(ev); }
    return 0;
}
HANDLE WINAPI ws2_32_WSACreateEvent(VOID) { HANDLE WINAPI kernel32_CreateEventW(LPSECURITY_ATTRIBUTES, BOOL, BOOL, LPCWSTR); return kernel32_CreateEventW(NULL, TRUE, FALSE, NULL); }
BOOL WINAPI ws2_32_WSACloseEvent(HANDLE e) { return W32CloseHandle(e); }
BOOL WINAPI ws2_32_WSASetEvent(HANDLE e) { BOOL WINAPI kernel32_SetEvent(HANDLE); return kernel32_SetEvent(e); }
BOOL WINAPI ws2_32_WSAResetEvent(HANDLE e) { BOOL WINAPI kernel32_ResetEvent(HANDLE); return kernel32_ResetEvent(e); }
DWORD WINAPI ws2_32_WSAWaitForMultipleEvents(DWORD n, const HANDLE *h, BOOL all, DWORD t, BOOL alert)
{
    DWORD WINAPI kernel32_WaitForMultipleObjectsEx(DWORD, const HANDLE *, BOOL, DWORD, BOOL);
    return kernel32_WaitForMultipleObjectsEx(n, h, all, t, alert);
}

/* ------------------------------------------------------------ options and names */
int WINAPI ws2_32_setsockopt(SOCKET s, int lvl, int opt, const CHAR *v, int len) { UNREFERENCED_PARAMETER(lvl); UNREFERENCED_PARAMETER(opt); UNREFERENCED_PARAMETER(v); UNREFERENCED_PARAMETER(len); return S(s) ? 0 : SOCKET_ERROR; }
int WINAPI ws2_32_getsockopt(SOCKET s, int lvl, int opt, CHAR *v, int *len)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if (v && len && *len >= 4) {
        int val = 0;
        if (lvl == SOL_SOCKET && opt == 0x1007 /* SO_ERROR */) { val = k->State == SK_FAILED ? k->Error : 0; }
        else if (lvl == SOL_SOCKET && (opt == 0x1001 || opt == 0x1002)) val = 65536;     /* buffer sizes */
        else if (lvl == SOL_SOCKET && opt == 0x1008) val = SOCK_STREAM;                  /* SO_TYPE */
        *(int *)v = val;
        *len = 4;
    }
    return 0;
}
static VOID FillAddr(SOCKADDR *a, int *len, ULONG Addr, USHORT Port)
{
    if (!a || !len || *len < (int)sizeof(SOCKADDR_IN)) return;
    SOCKADDR_IN *in = (SOCKADDR_IN *)a;
    memset(in, 0, sizeof(*in));
    in->sin_family = AF_INET;
    in->sin_addr = Addr;
    in->sin_port = Port;
    *len = sizeof(SOCKADDR_IN);
}
int WINAPI ws2_32_getpeername(SOCKET s, SOCKADDR *a, int *len)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    if (k->State != SK_CONNECTED) { SetErr(WSAENOTCONN); return SOCKET_ERROR; }
    FillAddr(a, len, k->Addr, k->Port);
    return 0;
}
int WINAPI ws2_32_getsockname(SOCKET s, SOCKADDR *a, int *len)
{
    WSOCK *k = S(s);
    if (!k) return SOCKET_ERROR;
    NET_CONFIG c;
    NetQueryConfig(&c);
    ULONG ip = c.Address;
    FillAddr(a, len, ((ip & 0xFF) << 24) | ((ip & 0xFF00) << 8) | ((ip >> 8) & 0xFF00) | (ip >> 24), 0x0401);
    return 0;
}

ULONG WINAPI ws2_32_htonl(ULONG v) { return ((v & 0xFF) << 24) | ((v & 0xFF00) << 8) | ((v >> 8) & 0xFF00) | (v >> 24); }
ULONG WINAPI ws2_32_ntohl(ULONG v) { return ws2_32_htonl(v); }
USHORT WINAPI ws2_32_htons(USHORT v) { return (USHORT)((v >> 8) | (v << 8)); }
USHORT WINAPI ws2_32_ntohs(USHORT v) { return ws2_32_htons(v); }

ULONG WINAPI ws2_32_inet_addr(const CHAR *s)
{
    ULONG parts[4] = { 0 }, n = 0;
    if (!s) return 0xFFFFFFFF;
    while (*s == ' ') s++;
    for (;;) {
        if (*s < '0' || *s > '9') return 0xFFFFFFFF;
        ULONG v = 0;
        while (*s >= '0' && *s <= '9') v = v * 10 + (ULONG)(*s++ - '0');
        if (n >= 4 || v > 255) return 0xFFFFFFFF;
        parts[n++] = v;
        if (*s == '.') { s++; continue; }
        break;
    }
    if (n != 4 || (*s && *s != ' ')) return 0xFFFFFFFF;
    return parts[0] | (parts[1] << 8) | (parts[2] << 16) | (parts[3] << 24);
}
PCHAR WINAPI ws2_32_inet_ntoa(ULONG a)
{
    PW32_THREAD t = W32CurrentThread();
    static CHAR shared[16];
    PCHAR out = t ? (PCHAR)t->Teb + W32_TEB_SIZE - 64 : shared;      /* per thread, like Windows */
    _snprintf(out, 16, "%u.%u.%u.%u", a & 0xFF, (a >> 8) & 0xFF, (a >> 16) & 0xFF, a >> 24);
    return out;
}

/* host lookups: one HOSTENT per thread, in its TEB's spare room */
typedef struct { HOSTENT H; PCHAR List[2], Aliases[1]; ULONG Addr; CHAR Name[128]; } HOSTBUF;
HOSTENT *WINAPI ws2_32_gethostbyname(const CHAR *name)
{
    if (!name) { SetErr(WSAEFAULT); return NULL; }
    ULONG addr = ws2_32_inet_addr(name);
    if (addr == 0xFFFFFFFF) {
        ULONG host;
        if (!_stricmp(name, "localhost")) host = 0x7F000001;
        else if (!NT_SUCCESS(NetResolve(name, &host, 8000))) { SetErr(WSAHOST_NOT_FOUND); return NULL; }
        addr = ws2_32_htonl(host);
    }
    PW32_PROCESS P = W32CurrentProcess();
    static HOSTBUF shared;
    HOSTBUF *b = P ? W32HeapAlloc(P->ProcessHeap, HEAP_ZERO_MEMORY, sizeof(HOSTBUF)) : &shared;     /* lives on: programs keep pointers */
    if (!b) return NULL;
    strncpy(b->Name, name, sizeof(b->Name) - 1);
    b->Addr = addr;
    b->List[0] = (PCHAR)&b->Addr;
    b->H.h_name = b->Name;
    b->H.h_aliases = b->Aliases;
    b->H.h_addrtype = AF_INET;
    b->H.h_length = 4;
    b->H.h_addr_list = b->List;
    return &b->H;
}
HOSTENT *WINAPI ws2_32_gethostbyaddr(const CHAR *a, int len, int type)
{
    UNREFERENCED_PARAMETER(type);
    if (!a || len < 4) { SetErr(WSAEFAULT); return NULL; }
    return ws2_32_gethostbyname(ws2_32_inet_ntoa(*(const ULONG *)a));
}
int WINAPI ws2_32_gethostname(CHAR *name, int len)
{
    if (!name || len < 7) { SetErr(WSAEFAULT); return SOCKET_ERROR; }
    strcpy(name, "apexos");
    return 0;
}
static const struct { PCSTR Name; USHORT Port; } Services[] = {
    { "http", 80 }, { "https", 443 }, { "ftp", 21 }, { "smtp", 25 }, { "pop3", 110 }, { "imap", 143 }, { "telnet", 23 },
    { "ssh", 22 }, { "nntp", 119 }, { "domain", 53 }, { "irc", 6667 },
};
SERVENT *WINAPI ws2_32_getservbyname(const CHAR *name, const CHAR *proto)
{
    static SERVENT s;
    static PCHAR none[1];
    for (ULONG i = 0; name && i < ARRAYSIZE(Services); i++)
        if (!_stricmp(name, Services[i].Name)) {
            s.s_name = (PCHAR)Services[i].Name;
            s.s_aliases = none;
            s.s_port = (SHORT)ws2_32_htons(Services[i].Port);
            s.s_proto = (PCHAR)(proto ? proto : "tcp");
            return &s;
        }
    SetErr(WSANO_DATA);
    return NULL;
}
SERVENT *WINAPI ws2_32_getservbyport(int port, const CHAR *proto)
{
    for (ULONG i = 0; i < ARRAYSIZE(Services); i++)
        if (ws2_32_htons(Services[i].Port) == (USHORT)port) return ws2_32_getservbyname(Services[i].Name, proto);
    SetErr(WSANO_DATA);
    return NULL;
}
PROTOENT *WINAPI ws2_32_getprotobyname(const CHAR *name)
{
    static PROTOENT p;
    static PCHAR none[1];
    if (!name || _stricmp(name, "tcp")) { SetErr(WSANO_DATA); return NULL; }
    p.p_name = "tcp"; p.p_aliases = none; p.p_proto = IPPROTO_TCP;
    return &p;
}
PROTOENT *WINAPI ws2_32_getprotobynumber(int n) { return n == IPPROTO_TCP ? ws2_32_getprotobyname("tcp") : (SetErr(WSANO_DATA), NULL); }

/* the asynchronous lookups: done straight away, and the window hears so */
HANDLE WINAPI ws2_32_WSAAsyncGetHostByName(HWND h, UINT Msg, const CHAR *name, CHAR *buf, int len)
{
    HOSTENT *he = ws2_32_gethostbyname(name);
    int err = he ? 0 : WSAHOST_NOT_FOUND;
    if (he && buf && len >= (int)sizeof(HOSTBUF)) {
        HOSTBUF *b = (HOSTBUF *)buf;
        memcpy(b, CONTAINING_RECORD(he, HOSTBUF, H), sizeof(HOSTBUF));
        b->List[0] = (PCHAR)&b->Addr;
        b->H.h_name = b->Name;
        b->H.h_aliases = b->Aliases;
        b->H.h_addr_list = b->List;
    } else if (he) err = 10055;     /* WSAENOBUFS */
    static ULONG next = 1;
    HANDLE task = (HANDLE)(ULONG_PTR)next++;
    user32_PostMessageW(h, Msg, (WPARAM)task, MAKELPARAM(err ? 0 : sizeof(HOSTBUF), err));
    return task;
}
int WINAPI ws2_32_WSACancelAsyncRequest(HANDLE t) { UNREFERENCED_PARAMETER(t); return 0; }
BOOL WINAPI ws2_32_WSAIsBlocking(VOID) { return FALSE; }
int WINAPI ws2_32_WSACancelBlockingCall(VOID) { return 0; }
PVOID WINAPI ws2_32_WSASetBlockingHook(PVOID f) { UNREFERENCED_PARAMETER(f); return NULL; }
int WINAPI ws2_32_WSAUnhookBlockingHook(VOID) { return 0; }
int WINAPI ws2_32_WSAIoctl(SOCKET s, DWORD c, PVOID in, DWORD ni, PVOID out, DWORD no, LPDWORD ret, PVOID ov, PVOID cr)
{
    UNREFERENCED_PARAMETER(c); UNREFERENCED_PARAMETER(in); UNREFERENCED_PARAMETER(ni); UNREFERENCED_PARAMETER(out);
    UNREFERENCED_PARAMETER(no); UNREFERENCED_PARAMETER(ov); UNREFERENCED_PARAMETER(cr);
    if (ret) *ret = 0;
    if (!S(s)) return SOCKET_ERROR;
    SetErr(WSAEOPNOTSUPP);
    return SOCKET_ERROR;
}

/* getaddrinfo (XP's ws2_32): IPv4 addresses for a name and port */
typedef struct _ADDRINFO { int ai_flags, ai_family, ai_socktype, ai_protocol; SIZE_T ai_addrlen; PCHAR ai_canonname; SOCKADDR *ai_addr; struct _ADDRINFO *ai_next; } ADDRINFO;
int WINAPI ws2_32_getaddrinfo(const CHAR *node, const CHAR *service, const ADDRINFO *hints, ADDRINFO **res)
{
    if (!res) return WSAEINVAL;
    *res = NULL;
    if (hints && hints->ai_family && hints->ai_family != AF_INET) return WSAEAFNOSUPPORT;
    if (hints && hints->ai_socktype && hints->ai_socktype != SOCK_STREAM) return WSAESOCKTNOSUPPORT;
    ULONG addr = 0x0100007F;
    if (node) {
        HOSTENT *he = ws2_32_gethostbyname(node);
        if (!he) return WSAHOST_NOT_FOUND;
        addr = *(PULONG)he->h_addr_list[0];
    }
    USHORT port = 0;
    if (service) {
        if (*service >= '0' && *service <= '9') { ULONG v = 0; for (PCSTR p = service; *p >= '0' && *p <= '9'; p++) v = v * 10 + (ULONG)(*p - '0'); port = ws2_32_htons((USHORT)v); }
        else { SERVENT *sv = ws2_32_getservbyname(service, "tcp"); if (!sv) return 10109; /* WSATYPE_NOT_FOUND */ port = (USHORT)sv->s_port; }
    }
    PW32_PROCESS P = W32CurrentProcess();
    if (!P) return 8;   /* WSA_NOT_ENOUGH_MEMORY */
    ADDRINFO *ai = W32HeapAlloc(P->ProcessHeap, HEAP_ZERO_MEMORY, sizeof(ADDRINFO) + sizeof(SOCKADDR_IN));
    if (!ai) return 8;
    SOCKADDR_IN *in = (SOCKADDR_IN *)(ai + 1);
    in->sin_family = AF_INET;
    in->sin_port = port;
    in->sin_addr = addr;
    ai->ai_family = AF_INET;
    ai->ai_socktype = SOCK_STREAM;
    ai->ai_protocol = IPPROTO_TCP;
    ai->ai_addrlen = sizeof(SOCKADDR_IN);
    ai->ai_addr = (SOCKADDR *)in;
    *res = ai;
    return 0;
}
VOID WINAPI ws2_32_freeaddrinfo(ADDRINFO *a)
{
    PW32_PROCESS P = W32CurrentProcess();
    while (a && P) { ADDRINFO *n = a->ai_next; W32HeapFree(P->ProcessHeap, 0, a); a = n; }
}
