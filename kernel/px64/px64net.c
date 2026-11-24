/*
 * px64net.c - 64-bit Linux programs: Unix domain sockets and epoll (Milestone 39); AF_INET
 * sockets are px64inet.c's
 *
 * AF_UNIX sockets, stream, datagram and seqpacket: socketpair, bind/listen/accept/connect by
 * path (relative to the working folder, as Wine's "socket" is) or in the abstract namespace,
 * and sendmsg/recvmsg with SCM_RIGHTS, which is how wineserver and its clients pass each other
 * file descriptors. Bound names live in a table, not on disk: stat() sees a socket there, and
 * unlink() takes the name away. Each socket keeps a queue of what was sent to it; a piece that
 * carries descriptors isn't read together with the data before it, as on Linux.
 *
 * epoll keeps its interest list per epoll file; epoll_wait looks at every entry (level
 * triggered) and sleeps on all of their wait queues. A file that goes leaves every set.
 */
#include "px64.h"
#ifdef __x86_64__

#define SOCK_STREAM     1
#define SOCK_DGRAM      2
#define SOCK_SEQPACKET  5
#define SOCK_NONBLOCK   04000
#define SOCK_CLOEXEC    02000000
#define MSG_PEEK        0x2
#define MSG_CTRUNC      0x8
#define MSG_TRUNC       0x20
#define MSG_DONTWAIT    0x40
#define MSG_WAITALL     0x100
#define MSG_NOSIGNAL    0x4000
#define MSG_CMSG_CLOEXEC 0x40000000
#define O_NONBLOCK      04000
#define POLLIN      0x001
#define POLLOUT     0x004
#define POLLERR     0x008
#define POLLHUP     0x010
#define POLLRDNORM  0x040
#define POLLWRNORM  0x100
#define POLLRDHUP   0x2000
#define SOCK_BUF    (256u * 1024)
#define MAX_FDS     32

typedef struct _P64_SKB {
    LIST_ENTRY Link;
    ULONG Len, Off;
    ULONG NFds;
    PP64_FILE Fds[MAX_FDS];
    UCHAR Data[1];
} P64_SKB;

enum { S_NEW, S_LISTEN, S_CONNECTED };

struct _P64_SOCK {
    LONG Refs;
    UCHAR Type, State;
    BOOLEAN Closed, RdShut, WrShut, PeerGone, Bound;
    struct _P64_SOCK *Peer;
    LIST_ENTRY Rx;
    ULONG RxBytes;
    LIST_ENTRY Backlog;             /* a listener's connections waiting for accept */
    LIST_ENTRY BacklogLink;
    ULONG BacklogCount, BacklogMax;
    LIST_ENTRY BoundLink;
    CHAR Path[300];                 /* the bound name: a normalized path, or "@name" */
    CHAR PeerPath[300];
    ULONG Pid, PeerPid;
    P64_WQ Wq;
};

/* sendto/recvfrom build their msghdr in the kernel */
static BOOLEAN UR(ULONGLONG A, ULONGLONG L, BOOLEAN W)
{
    if ((A >= 0x80000000ull && A < 0x100000000ull) || A >= 0xFFFF800000000000ull) return TRUE;
    return P64UserRange(A, L, W);
}

static FAST_MUTEX SockLock;
static LIST_ENTRY BoundList;
static BOOLEAN NetReady;

static VOID NetInit(VOID)
{
    if (NetReady) return;
    ExInitializeFastMutex(&SockLock);
    InitializeListHead(&BoundList);
    NetReady = TRUE;
}

/* ------------------------------------------------------------ sockets */
static P64_SOCK *NewSock(UCHAR Type)
{
    P64_SOCK *s = ExAllocatePoolZero(NonPagedPool, sizeof(P64_SOCK), 'kS46');
    if (!s) return NULL;
    s->Refs = 1;
    s->Type = Type;
    InitializeListHead(&s->Rx);
    InitializeListHead(&s->Backlog);
    P64WqInit(&s->Wq);
    PP64_PROCESS p = P64CurrentProcess();
    s->Pid = p ? p->Pid : 0;
    return s;
}

static VOID SockDeref(P64_SOCK *S)
{
    if (InterlockedDecrement(&S->Refs) > 0) return;
    ExFreePool(S);
}

static VOID FreeSkb(P64_SKB *b)
{
    for (ULONG i = 0; i < b->NFds; i++) P64FileRelease(b->Fds[i]);
    ExFreePool(b);
}

static VOID CloseLocked(P64_SOCK *S, LIST_ENTRY *Dead);

/* the last file of this end went (SockLock held); skbs to free go on Dead (freed unlocked: they
   hold files, which may be sockets themselves) */
static VOID CloseLocked(P64_SOCK *S, LIST_ENTRY *Dead)
{
    S->Closed = TRUE;
    if (S->Bound) { RemoveEntryList(&S->BoundLink); S->Bound = FALSE; }
    while (!IsListEmpty(&S->Rx)) { PLIST_ENTRY e = RemoveHeadList(&S->Rx); InsertTailList(Dead, e); }
    S->RxBytes = 0;
    while (!IsListEmpty(&S->Backlog)) {                     /* connections nobody accepted */
        P64_SOCK *n = CONTAINING_RECORD(RemoveHeadList(&S->Backlog), P64_SOCK, BacklogLink);
        CloseLocked(n, Dead);
        SockDeref(n);
    }
    S->BacklogCount = 0;
    if (S->Peer) {
        P64_SOCK *p = S->Peer;
        S->Peer = NULL;
        if (S->Type != SOCK_DGRAM && p->Peer == S) { p->PeerGone = TRUE; P64WqWake(&p->Wq); }
        SockDeref(p);
    }
    P64WqWake(&S->Wq);
}

VOID P64SockRelease(P64_SOCK *S)
{
    LIST_ENTRY dead;
    InitializeListHead(&dead);
    ExAcquireFastMutex(&SockLock);
    CloseLocked(S, &dead);
    ExReleaseFastMutex(&SockLock);
    while (!IsListEmpty(&dead)) FreeSkb(CONTAINING_RECORD(RemoveHeadList(&dead), P64_SKB, Link));
    SockDeref(S);
}

P64_WQ *P64SockWq(P64_SOCK *S) { return &S->Wq; }

static P64_SOCK *FindBound(PCSTR Name, UCHAR Type)
{
    for (PLIST_ENTRY e = BoundList.Flink; e != &BoundList; e = e->Flink) {
        P64_SOCK *s = CONTAINING_RECORD(e, P64_SOCK, BoundLink);
        if (!strcmp(s->Path, Name) && (!Type || s->Type == Type)) return s;
    }
    return NULL;
}

BOOLEAN P64SocketAt(PCSTR Unix)
{
    NetInit();
    ExAcquireFastMutex(&SockLock);
    BOOLEAN r = FindBound(Unix, 0) != NULL;
    ExReleaseFastMutex(&SockLock);
    return r;
}

/* unlink(): the name goes; the socket itself carries on */
BOOLEAN P64SocketUnbind(PCSTR Unix)
{
    NetInit();
    ExAcquireFastMutex(&SockLock);
    P64_SOCK *s = FindBound(Unix, 0);
    if (s) { RemoveEntryList(&s->BoundLink); s->Bound = FALSE; }
    ExReleaseFastMutex(&SockLock);
    return s != NULL;
}

ULONG P64SockPoll(P64_SOCK *S, ULONG Events)
{
    UNREFERENCED_PARAMETER(Events);
    ULONG r = 0;
    ExAcquireFastMutex(&SockLock);
    if (S->State == S_LISTEN) { if (S->BacklogCount) r |= POLLIN | POLLRDNORM; }
    else if (S->Type == SOCK_DGRAM) {
        if (S->RxBytes || !IsListEmpty(&S->Rx)) r |= POLLIN | POLLRDNORM;
        r |= POLLOUT | POLLWRNORM;
    } else if (S->State == S_CONNECTED) {
        if (!IsListEmpty(&S->Rx) || S->PeerGone || S->RdShut) r |= POLLIN | POLLRDNORM;
        if (S->PeerGone) r |= POLLRDHUP;
        if (S->PeerGone && (S->WrShut || !S->Peer || S->Peer->Closed)) r |= POLLHUP;
        if (S->Peer && !S->Peer->Closed && !S->Peer->RdShut && !S->WrShut && S->Peer->RxBytes < SOCK_BUF) r |= POLLOUT | POLLWRNORM;
        else if (S->WrShut || !S->Peer || S->Peer->Closed) r |= POLLOUT | POLLERR;   /* a write would fail at once */
    } else r |= POLLOUT | POLLHUP;
    ExReleaseFastMutex(&SockLock);
    return r;
}

LONG P64SockPending(P64_SOCK *S)
{
    ExAcquireFastMutex(&SockLock);
    LONG n = 0;
    if (S->Type == SOCK_STREAM) n = (LONG)S->RxBytes;
    else if (!IsListEmpty(&S->Rx)) { P64_SKB *b = CONTAINING_RECORD(S->Rx.Flink, P64_SKB, Link); n = (LONG)(b->Len - b->Off); }
    ExReleaseFastMutex(&SockLock);
    return n;
}

static LONG NewSockFd(P64_SOCK *S, ULONG Flags)
{
    PP64_FILE f = P64NewFile(P64F_SOCKET);
    if (!f) return -L_ENOMEM;
    f->Sock = S;
    f->Flags = 2 | (Flags & SOCK_NONBLOCK);
    LONG fd = P64FdAlloc(f, 0, (Flags & SOCK_CLOEXEC) != 0);
    if (fd < 0) { f->Sock = NULL; P64FileRelease(f); }
    return fd;
}

static P64_SOCK *SockOf(LONG Fd, PP64_FILE *F)
{
    PP64_FILE f = P64FdGet(Fd);
    *F = f;
    if (!f) return NULL;
    if (f->Type != P64F_SOCKET) return NULL;
    return f->Sock;
}

/* a sockaddr_un from the program: the name in our table's form */
static LONG SockName(ULONGLONG Addr, ULONG Len, PCHAR Out)
{
    if (Len < 3 || Len > 110 || !P64UserRange(Addr, Len, FALSE)) return -L_EINVAL;
    PUCHAR a = (PUCHAR)Addr;
    if (*(PUSHORT)a != 1) return -L_EAFNOSUPPORT;
    if (a[2] == 0) {                                        /* abstract */
        Out[0] = '@';
        ULONG n = MIN(Len - 3, 290u);
        for (ULONG i = 0; i < n; i++) Out[1 + i] = a[3 + i] ? (CHAR)a[3 + i] : '_';
        Out[1 + n] = 0;
        return 0;
    }
    CHAR path[110];
    ULONG n = MIN(Len - 2, 108u);
    memcpy(path, a + 2, n);
    path[n] = 0;
    return P64Normalize(P64CurrentProcess(), -100, path, Out, 300);
}

static LONG PutName(PCSTR Name, ULONGLONG Addr, ULONGLONG LenPtr)
{
    if (!Addr || !LenPtr) return 0;
    if (!P64UserRange(LenPtr, 4, TRUE)) return -L_EFAULT;
    ULONG room = *(PULONG)LenPtr;
    UCHAR a[112];
    memset(a, 0, sizeof(a));
    *(PUSHORT)a = 1;
    ULONG len = 2;
    if (Name && Name[0] == '@') { ULONG n = MIN((ULONG)strlen(Name + 1), 107u); memcpy(a + 3, Name + 1, n); len = 3 + n; }
    else if (Name && Name[0]) { ULONG n = MIN((ULONG)strlen(Name), 107u); memcpy(a + 2, Name, n); len = 2 + n + 1; }
    ULONG c = MIN(room, len);
    if (c && !P64UserRange(Addr, c, TRUE)) return -L_EFAULT;
    memcpy((PVOID)Addr, a, c);
    *(PULONG)LenPtr = len;
    return 0;
}

/* the same, with the length in a msghdr (maybe kernel memory) */
static VOID PutNameK(PCSTR Name, ULONGLONG Addr, ULONGLONG LenPtr)
{
    ULONG room = *(PULONG)LenPtr;
    UCHAR a[112];
    memset(a, 0, sizeof(a));
    *(PUSHORT)a = 1;
    ULONG len = 2;
    if (Name && Name[0] == '@') { ULONG n = MIN((ULONG)strlen(Name + 1), 107u); memcpy(a + 3, Name + 1, n); len = 3 + n; }
    else if (Name && Name[0]) { ULONG n = MIN((ULONG)strlen(Name), 107u); memcpy(a + 2, Name, n); len = 2 + n + 1; }
    ULONG c = MIN(room, len);
    if (c && P64UserRange(Addr, c, TRUE)) memcpy((PVOID)Addr, a, c);
    *(PULONG)LenPtr = len;
}

static LONG Socket(ULONG Domain, ULONG Type, ULONG Proto)
{
    NetInit();
    ULONG t = Type & 0xF;
    if (Domain == 2) return P64InetSocket(Type, Proto);     /* AF_INET: px64inet.c */
    if (Domain != 1) return -L_EAFNOSUPPORT;                /* not AF_INET6, AF_NETLINK... */
    if (t != SOCK_STREAM && t != SOCK_DGRAM && t != SOCK_SEQPACKET) return -L_EPROTOTYPE;
    P64_SOCK *s = NewSock((UCHAR)t);
    if (!s) return -L_ENOMEM;
    LONG fd = NewSockFd(s, Type);
    if (fd < 0) SockDeref(s);
    return fd;
}

static LONG Socketpair(ULONG Domain, ULONG Type, PLONG Out)
{
    NetInit();
    ULONG t = Type & 0xF;
    if (Domain != 1) return -L_EAFNOSUPPORT;
    if (t != SOCK_STREAM && t != SOCK_DGRAM && t != SOCK_SEQPACKET) return -L_EPROTOTYPE;
    if (!P64UserRange((ULONG_PTR)Out, 8, TRUE)) return -L_EFAULT;
    P64_SOCK *a = NewSock((UCHAR)t), *b = NewSock((UCHAR)t);
    if (!a || !b) { if (a) SockDeref(a); if (b) SockDeref(b); return -L_ENOMEM; }
    a->State = b->State = S_CONNECTED;
    a->Peer = b; b->Peer = a;
    a->Refs++; b->Refs++;
    a->PeerPid = b->PeerPid = a->Pid;
    LONG fa = NewSockFd(a, Type);
    if (fa < 0) { P64SockRelease(a); SockDeref(b); return fa; }   /* b's last ref is a's peer pointer */
    LONG fb = NewSockFd(b, Type);
    if (fb < 0) { P64Close(fa); P64SockRelease(b); return fb; }
    Out[0] = fa;
    Out[1] = fb;
    return 0;
}

static LONG Bind(LONG Fd, ULONGLONG Addr, ULONG Len)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    LONG r;
    if (!s) { r = f ? -L_ENOTSOCK : -L_EBADF; goto out; }
    CHAR name[300];
    r = SockName(Addr, Len, name);
    if (r) goto out;
    ExAcquireFastMutex(&SockLock);
    if (s->Bound) r = -L_EINVAL;
    else if (FindBound(name, 0)) r = -L_EADDRINUSE;
    else { strcpy(s->Path, name); s->Bound = TRUE; InsertTailList(&BoundList, &s->BoundLink); }
    ExReleaseFastMutex(&SockLock);
out:
    if (f) P64FileRelease(f);
    return r;
}

static LONG Listen(LONG Fd, LONG Backlog)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    LONG r = 0;
    if (!s) r = f ? -L_ENOTSOCK : -L_EBADF;
    else if (s->Type == SOCK_DGRAM) r = -L_EOPNOTSUPP;
    else {
        ExAcquireFastMutex(&SockLock);
        if (s->State == S_CONNECTED) r = -L_EINVAL;
        else { s->State = S_LISTEN; s->BacklogMax = (ULONG)MAX(MIN(Backlog, 4096), 16); }
        ExReleaseFastMutex(&SockLock);
    }
    if (f) P64FileRelease(f);
    return r;
}

static LONG Connect(LONG Fd, ULONGLONG Addr, ULONG Len)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    LONG r;
    if (!s) { r = f ? -L_ENOTSOCK : -L_EBADF; goto out; }
    CHAR name[300];
    r = SockName(Addr, Len, name);
    if (r) goto out;
    ExAcquireFastMutex(&SockLock);
    P64_SOCK *l = FindBound(name, s->Type);
    if (s->Type == SOCK_DGRAM) {
        if (!l) r = -L_ECONNREFUSED;
        else {
            if (s->Peer) SockDeref(s->Peer);
            s->Peer = l;
            l->Refs++;
            s->State = S_CONNECTED;
            strcpy(s->PeerPath, name);
        }
    } else if (s->State == S_CONNECTED) r = -L_EISCONN;
    else if (!l || l->State != S_LISTEN || l->Closed) r = -L_ECONNREFUSED;
    else if (l->BacklogCount >= l->BacklogMax) r = -L_EAGAIN;
    else {
        P64_SOCK *n = NewSock(s->Type);
        if (!n) r = -L_ENOMEM;
        else {
            n->Pid = l->Pid;
            n->State = s->State = S_CONNECTED;
            n->Peer = s; s->Peer = n;
            n->Refs++; s->Refs++;
            n->PeerPid = s->Pid;
            s->PeerPid = l->Pid;
            strcpy(n->Path, l->Path);
            strcpy(s->PeerPath, l->Path);
            InsertTailList(&l->Backlog, &n->BacklogLink);   /* the backlog has n's first ref */
            l->BacklogCount++;
            P64WqWake(&l->Wq);
        }
    }
    ExReleaseFastMutex(&SockLock);
out:
    if (f) P64FileRelease(f);
    return r;
}

static LONG Accept(LONG Fd, ULONGLONG Addr, ULONGLONG LenPtr, ULONG Flags)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    LONG r;
    if (!s) { r = f ? -L_ENOTSOCK : -L_EBADF; goto out; }
    if (s->State != S_LISTEN) { r = -L_EINVAL; goto out; }
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    for (;;) {
        ExAcquireFastMutex(&SockLock);
        if (s->BacklogCount) {
            P64_SOCK *n = CONTAINING_RECORD(RemoveHeadList(&s->Backlog), P64_SOCK, BacklogLink);
            s->BacklogCount--;
            ExReleaseFastMutex(&SockLock);
            r = NewSockFd(n, Flags);
            if (r < 0) P64SockRelease(n);
            else PutName("", Addr, LenPtr);
            break;
        }
        ExReleaseFastMutex(&SockLock);
        if (f->Flags & O_NONBLOCK) { r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(&s->Wq, &we); waiting = TRUE; continue; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    if (waiting) P64WqDel(&we);
out:
    if (f) P64FileRelease(f);
    return r;
}

/* sending: Data (kernel memory) and maybe files, to S's peer or to the named socket (datagrams) */
static LONG SendKernel(PP64_FILE F, P64_SOCK *S, PUCHAR Data, ULONG Len, PP64_FILE *Fds, ULONG NFds, ULONG Flags, PCSTR To)
{
    BOOLEAN nonblock = (F->Flags & O_NONBLOCK) || (Flags & MSG_DONTWAIT);
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    ULONG done = 0;
    LONG r = 0;
    BOOLEAN record = S->Type != SOCK_STREAM;
    if (record && Len > SOCK_BUF) return -L_EMSGSIZE;
    for (;;) {
        ExAcquireFastMutex(&SockLock);
        P64_SOCK *dst = NULL;
        if (S->Type == SOCK_DGRAM && To) dst = FindBound(To, SOCK_DGRAM);
        else dst = S->Peer;
        if (S->WrShut || (S->Type != SOCK_DGRAM && (S->PeerGone || (dst && (dst->Closed || dst->RdShut))))) {
            ExReleaseFastMutex(&SockLock);
            if (!done) {
                if (!(Flags & MSG_NOSIGNAL)) P64SendSignal(P64CurrentProcess(), P64CurrentThread(), 13, NULL);
                r = -L_EPIPE;
            }
            break;
        }
        if (!dst) { ExReleaseFastMutex(&SockLock); r = S->Type == SOCK_DGRAM ? (To ? -L_ECONNREFUSED : -L_EDESTADDRREQ) : -L_ENOTCONN; break; }
        if (dst->Closed) { ExReleaseFastMutex(&SockLock); r = -L_ECONNREFUSED; break; }
        ULONG room = dst->RxBytes < SOCK_BUF ? SOCK_BUF - dst->RxBytes : 0;
        ULONG want = Len - done;
        ULONG n = record ? (room >= want || !dst->RxBytes ? want : 0) : MIN(room, want);
        if (n || (!want && !done)) {
            P64_SKB *b = ExAllocatePoolZero(NonPagedPool, sizeof(P64_SKB) + n, 'bS46');
            if (!b) { ExReleaseFastMutex(&SockLock); r = done ? 0 : -L_ENOMEM; break; }
            memcpy(b->Data, Data + done, n);
            b->Len = n;
            if (!done && NFds) {                            /* the files go with the first piece */
                for (ULONG i = 0; i < NFds; i++) b->Fds[i] = Fds[i];
                b->NFds = NFds;
                NFds = 0;
            }
            InsertTailList(&dst->Rx, &b->Link);
            dst->RxBytes += n;
            P64WqWake(&dst->Wq);
            done += n;
            ExReleaseFastMutex(&SockLock);
            if (done >= Len) break;
            continue;
        }
        ExReleaseFastMutex(&SockLock);
        if (nonblock) { if (!done) r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(&S->Wq, &we); waiting = TRUE; continue; }
        LONG b = P64Block(0, TRUE);
        if (b == -L_EINTR) { if (!done) r = b; break; }
    }
    if (waiting) P64WqDel(&we);
    for (ULONG i = 0; i < NFds; i++) P64FileRelease(Fds[i]);   /* not sent */
    return r ? r : (LONG)done;
}

/* receiving into Data (kernel memory); the files that came are handed back in Fds */
static LONG RecvKernel(PP64_FILE F, P64_SOCK *S, PUCHAR Data, ULONG Len, ULONG Flags, PP64_FILE *Fds, PULONG NFds,
                       PULONG OutFlags, PCHAR From)
{
    BOOLEAN nonblock = (F->Flags & O_NONBLOCK) || (Flags & MSG_DONTWAIT);
    P64_WAITENT we;
    BOOLEAN waiting = FALSE;
    LONG r = 0;
    ULONG got = 0;
    *NFds = 0;
    *OutFlags = 0;
    if (From) From[0] = 0;
    LIST_ENTRY dead;
    InitializeListHead(&dead);
    for (;;) {
        ExAcquireFastMutex(&SockLock);
        if (!IsListEmpty(&S->Rx)) {
            if (S->Type != SOCK_STREAM) {
                P64_SKB *b = CONTAINING_RECORD(S->Rx.Flink, P64_SKB, Link);
                ULONG n = MIN(Len, b->Len);
                memcpy(Data, b->Data, n);
                got = n;
                if (b->Len > Len) *OutFlags |= MSG_TRUNC;
                if (!(Flags & MSG_PEEK)) {
                    for (ULONG i = 0; i < b->NFds; i++) Fds[i] = b->Fds[i];
                    *NFds = b->NFds;
                    b->NFds = 0;
                    RemoveEntryList(&b->Link);
                    S->RxBytes -= b->Len;
                    InsertTailList(&dead, &b->Link);
                }
                r = (Flags & MSG_TRUNC) ? (LONG)b->Len : (LONG)n;
            } else {
                for (PLIST_ENTRY e = S->Rx.Flink; e != &S->Rx && got < Len;) {
                    P64_SKB *b = CONTAINING_RECORD(e, P64_SKB, Link);
                    e = e->Flink;
                    if (b->NFds && got) break;              /* files start a new read */
                    ULONG n = MIN(Len - got, b->Len - b->Off);
                    memcpy(Data + got, b->Data + b->Off, n);
                    got += n;
                    if (Flags & MSG_PEEK) { if (b->NFds) break; continue; }
                    if (b->NFds) {
                        for (ULONG i = 0; i < b->NFds; i++) Fds[i] = b->Fds[i];
                        *NFds = b->NFds;
                        b->NFds = 0;
                    }
                    b->Off += n;
                    S->RxBytes -= n;
                    if (b->Off >= b->Len) { RemoveEntryList(&b->Link); InsertTailList(&dead, &b->Link); }
                    if (*NFds) break;
                }
                r = (LONG)got;
            }
            if (!(Flags & MSG_PEEK) && S->Peer) P64WqWake(&S->Peer->Wq);   /* room for the writer */
            ExReleaseFastMutex(&SockLock);
            if ((Flags & MSG_WAITALL) && S->Type == SOCK_STREAM && got < Len && !*NFds && !(Flags & MSG_PEEK)) {
                /* not all there yet: keep what came and wait for the rest */
                Data += got; Len -= got;
                LONG more = RecvKernel(F, S, Data, Len, Flags, Fds, NFds, OutFlags, NULL);
                r = more > 0 ? r + more : r;
            }
            break;
        }
        BOOLEAN eof = S->PeerGone || S->RdShut || (S->Type == SOCK_STREAM && S->State != S_CONNECTED);
        ExReleaseFastMutex(&SockLock);
        if (eof && S->Type != SOCK_DGRAM) { r = 0; break; }
        if (!Len && S->Type == SOCK_STREAM) { r = 0; break; }
        if (nonblock) { r = -L_EAGAIN; break; }
        if (!waiting) { P64WqAdd(&S->Wq, &we); waiting = TRUE; continue; }
        r = P64Block(0, TRUE);
        if (r == -L_EINTR) break;
    }
    if (waiting) P64WqDel(&we);
    while (!IsListEmpty(&dead)) FreeSkb(CONTAINING_RECORD(RemoveHeadList(&dead), P64_SKB, Link));
    return r;
}

LONG P64SockRw(PP64_FILE F, PVOID Buf, ULONG Len, BOOLEAN Write)
{
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX(Len, 1u), 'bS46');
    if (!k) return -L_ENOMEM;
    LONG r;
    if (Write) { memcpy(k, Buf, Len); r = SendKernel(F, F->Sock, k, Len, NULL, 0, 0, NULL); }
    else {
        PP64_FILE fds[MAX_FDS];
        ULONG nfds, of;
        r = RecvKernel(F, F->Sock, k, Len, 0, fds, &nfds, &of, NULL);
        for (ULONG i = 0; i < nfds; i++) P64FileRelease(fds[i]);   /* read() drops passed files */
        if (r > 0) memcpy(Buf, k, r);
    }
    ExFreePool(k);
    return r;
}

/* struct msghdr: name, namelen, iov, iovlen, control, controllen, flags */
static LONG SendMsg(LONG Fd, ULONGLONG Msg, ULONG Flags)
{
    if (!UR(Msg, 56, FALSE)) return -L_EFAULT;
    PULONGLONG m = (PULONGLONG)Msg;
    ULONGLONG name = m[0], iov = m[2], iovlen = m[3], ctl = m[4], ctllen = m[5];
    ULONG namelen = (ULONG)m[1];
    if (iovlen > 1024 || !UR(iov, iovlen * 16, FALSE)) return -L_EFAULT;
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    if (!s) { if (f) P64FileRelease(f); return f ? -L_ENOTSOCK : -L_EBADF; }
    ULONGLONG total = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) total += ((PULONGLONG)iov)[i * 2 + 1];
    LONG r = 0;
    if (total > 16u << 20) { P64FileRelease(f); return -L_EMSGSIZE; }
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX((ULONG)total, 1u), 'bS46');
    if (!k) { P64FileRelease(f); return -L_ENOMEM; }
    ULONGLONG o = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) {
        ULONGLONG b = ((PULONGLONG)iov)[i * 2], l = ((PULONGLONG)iov)[i * 2 + 1];
        if (!l) continue;
        if (!P64UserRange(b, l, FALSE)) { r = -L_EFAULT; goto done; }
        memcpy(k + o, (PVOID)b, l);
        o += l;
    }
    PP64_FILE fds[MAX_FDS];
    ULONG nfds = 0;
    if (ctl && ctllen) {
        if (!P64UserRange(ctl, ctllen, FALSE)) { r = -L_EFAULT; goto done; }
        for (ULONGLONG c = 0; c + 16 <= ctllen;) {
            ULONGLONG clen = *(PULONGLONG)(ctl + c);
            LONG level = *(PLONG)(ctl + c + 8), type = *(PLONG)(ctl + c + 12);
            if (clen < 16 || c + clen > ctllen) break;
            if (level == 1 && type == 1) {                  /* SOL_SOCKET, SCM_RIGHTS */
                for (ULONGLONG d = 16; d + 4 <= clen && nfds < MAX_FDS; d += 4) {
                    PP64_FILE p = P64FdGet(*(PLONG)(ctl + c + d));
                    if (!p) { for (ULONG i = 0; i < nfds; i++) P64FileRelease(fds[i]); r = -L_EBADF; goto done; }
                    fds[nfds++] = p;
                }
            }
            c += (clen + 7) & ~7ull;
        }
    }
    CHAR to[300];
    PCSTR dest = NULL;
    if (name && namelen && s->Type == SOCK_DGRAM) {
        r = SockName(name, namelen, to);
        if (r) { for (ULONG i = 0; i < nfds; i++) P64FileRelease(fds[i]); goto done; }
        dest = to;
    }
    r = SendKernel(f, s, k, (ULONG)total, fds, nfds, Flags, dest);
done:
    ExFreePool(k);
    P64FileRelease(f);
    return r;
}

static LONG RecvMsg(LONG Fd, ULONGLONG Msg, ULONG Flags)
{
    if (!UR(Msg, 56, TRUE)) return -L_EFAULT;
    PULONGLONG m = (PULONGLONG)Msg;
    ULONGLONG name = m[0], iov = m[2], iovlen = m[3], ctl = m[4], ctllen = m[5];
    if (iovlen > 1024 || !UR(iov, iovlen * 16, FALSE)) return -L_EFAULT;
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    if (!s) { if (f) P64FileRelease(f); return f ? -L_ENOTSOCK : -L_EBADF; }
    ULONGLONG total = 0;
    for (ULONGLONG i = 0; i < iovlen; i++) total += ((PULONGLONG)iov)[i * 2 + 1];
    if (total > 16u << 20) total = 16u << 20;
    PUCHAR k = ExAllocatePoolWithTag(NonPagedPool, MAX((ULONG)total, 1u), 'bS46');
    if (!k) { P64FileRelease(f); return -L_ENOMEM; }
    PP64_FILE fds[MAX_FDS];
    ULONG nfds = 0, of = 0;
    CHAR from[300];
    LONG r = RecvKernel(f, s, k, (ULONG)total, Flags, fds, &nfds, &of, from);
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
    ULONGLONG used = 0;
    if (r >= 0 && nfds) {
        ULONG fit = ctllen >= 16 ? (ULONG)MIN((ctllen - 16) / 4, (ULONGLONG)nfds) : 0;
        if (fit < nfds) of |= MSG_CTRUNC;
        if (fit && P64UserRange(ctl, 16 + fit * 4, TRUE)) {
            *(PULONGLONG)ctl = 16 + fit * 4;
            *(PLONG)(ctl + 8) = 1;
            *(PLONG)(ctl + 12) = 1;
            for (ULONG i = 0; i < fit; i++) {
                LONG nfd = P64FdAlloc(fds[i], 0, (Flags & MSG_CMSG_CLOEXEC) != 0);
                if (nfd < 0) { P64FileRelease(fds[i]); nfd = -1; of |= MSG_CTRUNC; }
                *(PLONG)(ctl + 16 + i * 4) = nfd;
                fds[i] = NULL;
            }
            used = (16 + fit * 4 + 7) & ~7ull;
        }
        for (ULONG i = 0; i < nfds; i++) if (fds[i]) P64FileRelease(fds[i]);
    } else for (ULONG i = 0; i < nfds; i++) P64FileRelease(fds[i]);
    if (r >= 0) {
        m[5] = used;
        *(PULONG)(Msg + 48) = of;
        if (name && m[1]) PutNameK(from, name, Msg + 8);
        else *(PULONG)(Msg + 8) = 0;
    }
    ExFreePool(k);
    P64FileRelease(f);
    return r;
}

static LONG SockOpt(LONG Fd, LONG Level, LONG Opt, ULONGLONG Val, ULONGLONG LenPtr, BOOLEAN Get)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    if (!s) { if (f) P64FileRelease(f); return f ? -L_ENOTSOCK : -L_EBADF; }
    LONG r = 0;
    if (Get) {
        if (!P64UserRange(LenPtr, 4, TRUE)) { P64FileRelease(f); return -L_EFAULT; }
        ULONG room = *(PULONG)LenPtr;
        ULONG v[3] = { 0, 0, 0 }, len = 4;
        if (Level == 1) {
            switch (Opt) {
            case 3: v[0] = s->Type; break;                  /* SO_TYPE */
            case 4: v[0] = 0; break;                        /* SO_ERROR */
            case 7: case 8: v[0] = SOCK_BUF; break;         /* SO_SNDBUF, SO_RCVBUF */
            case 17: v[0] = s->PeerPid; v[1] = 1000; v[2] = 1000; len = 12; break;   /* SO_PEERCRED */
            case 30: v[0] = s->State == S_LISTEN; break;    /* SO_ACCEPTCONN */
            case 39: v[0] = 1; break;                       /* SO_DOMAIN: AF_UNIX */
            }
        }
        ULONG c = MIN(room, len);
        if (c && !P64UserRange(Val, c, TRUE)) r = -L_EFAULT;
        else { memcpy((PVOID)Val, v, c); *(PULONG)LenPtr = len; }
    }
    P64FileRelease(f);
    return r;
}

static LONG Shutdown(LONG Fd, LONG How)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    if (!s) { if (f) P64FileRelease(f); return f ? -L_ENOTSOCK : -L_EBADF; }
    ExAcquireFastMutex(&SockLock);
    LONG r = 0;
    if (s->State != S_CONNECTED) r = -L_ENOTCONN;
    else {
        if (How == 0 || How == 2) s->RdShut = TRUE;
        if (How == 1 || How == 2) {
            s->WrShut = TRUE;
            if (s->Peer && s->Type != SOCK_DGRAM) { s->Peer->PeerGone = TRUE; P64WqWake(&s->Peer->Wq); }
        }
        P64WqWake(&s->Wq);
    }
    ExReleaseFastMutex(&SockLock);
    P64FileRelease(f);
    return r;
}

static LONG SockAddr(LONG Fd, ULONGLONG Addr, ULONGLONG LenPtr, BOOLEAN Peer)
{
    PP64_FILE f;
    P64_SOCK *s = SockOf(Fd, &f);
    if (!s) { if (f) P64FileRelease(f); return f ? -L_ENOTSOCK : -L_EBADF; }
    CHAR n[300];
    ExAcquireFastMutex(&SockLock);
    BOOLEAN connected = s->State == S_CONNECTED;
    strcpy(n, Peer ? s->PeerPath : (s->Bound || s->Path[0] ? s->Path : ""));
    ExReleaseFastMutex(&SockLock);
    LONG r = (Peer && !connected) ? -L_ENOTCONN : PutName(n, Addr, LenPtr);
    P64FileRelease(f);
    return r;
}

/* ------------------------------------------------------------ epoll */
typedef struct { LONG Fd; PP64_FILE File; ULONG Events; ULONGLONG Data; BOOLEAN Disabled; } P64_EPITEM;

struct _P64_EPOLL {
    LIST_ENTRY Link;
    FAST_MUTEX Lock;
    P64_EPITEM *Items;
    ULONG Count, Cap;
};

static LIST_ENTRY Epolls = { &Epolls, &Epolls };
static FAST_MUTEX EpListLock;
static BOOLEAN EpReady;
#define EPOLLONESHOT (1u << 30)
#define EPOLLET      (1u << 31)

static VOID EpInit(VOID)
{
    if (EpReady) return;
    ExInitializeFastMutex(&EpListLock);
    EpReady = TRUE;
}

P64_WQ *P64EpollWq(P64_EPOLL *E) { UNREFERENCED_PARAMETER(E); return NULL; }

ULONG P64EpollPoll(P64_EPOLL *E, ULONG Events)
{
    ULONG r = 0;
    ExAcquireFastMutex(&E->Lock);
    for (ULONG i = 0; i < E->Count && !r; i++)
        if (!E->Items[i].Disabled && P64PollFile(E->Items[i].File, E->Items[i].Events | POLLERR | POLLHUP)) r = POLLIN | POLLRDNORM;
    ExReleaseFastMutex(&E->Lock);
    return r & (Events | POLLERR | POLLHUP);
}

VOID P64EpollRelease(P64_EPOLL *E)
{
    EpInit();
    ExAcquireFastMutex(&EpListLock);
    RemoveEntryList(&E->Link);
    ExReleaseFastMutex(&EpListLock);
    if (E->Items) ExFreePool(E->Items);
    ExFreePool(E);
}

VOID P64EpollForget(PP64_FILE F)
{
    if (!EpReady || F->Type == P64F_EPOLL) return;
    ExAcquireFastMutex(&EpListLock);
    for (PLIST_ENTRY e = Epolls.Flink; e != &Epolls; e = e->Flink) {
        P64_EPOLL *ep = CONTAINING_RECORD(e, P64_EPOLL, Link);
        ExAcquireFastMutex(&ep->Lock);
        for (ULONG i = 0; i < ep->Count;) {
            if (ep->Items[i].File == F) { ep->Items[i] = ep->Items[--ep->Count]; continue; }
            i++;
        }
        ExReleaseFastMutex(&ep->Lock);
    }
    ExReleaseFastMutex(&EpListLock);
}

static LONG EpollCreate(ULONG Flags)
{
    EpInit();
    P64_EPOLL *e = ExAllocatePoolZero(NonPagedPool, sizeof(P64_EPOLL), 'pE46');
    PP64_FILE f = P64NewFile(P64F_EPOLL);
    if (!e || !f) { if (e) ExFreePool(e); if (f) ExFreePool(f); return -L_ENOMEM; }
    ExInitializeFastMutex(&e->Lock);
    ExAcquireFastMutex(&EpListLock);
    InsertTailList(&Epolls, &e->Link);
    ExReleaseFastMutex(&EpListLock);
    f->Ep = e;
    f->Flags = 2;
    LONG fd = P64FdAlloc(f, 0, (Flags & 02000000) != 0);
    if (fd < 0) P64FileRelease(f);
    return fd;
}

static LONG EpollCtl(LONG EpFd, LONG Op, LONG Fd, ULONGLONG Event)
{
    PP64_FILE ef = P64FdGet(EpFd);
    if (!ef) return -L_EBADF;
    if (ef->Type != P64F_EPOLL) { P64FileRelease(ef); return -L_EINVAL; }
    P64_EPOLL *e = ef->Ep;
    PP64_FILE f = P64FdGet(Fd);
    LONG r = 0;
    ULONG events = 0;
    ULONGLONG data = 0;
    if (!f) { r = -L_EBADF; goto out; }
    if (f == ef) { r = -L_EINVAL; goto out; }
    if (Op != 2) {
        if (!P64UserRange(Event, 12, FALSE)) { r = -L_EFAULT; goto out; }
        events = *(PULONG)Event;
        memcpy(&data, (PVOID)(Event + 4), 8);              /* struct epoll_event is packed on x86-64 */
    }
    ExAcquireFastMutex(&e->Lock);
    LONG at = -1;
    for (ULONG i = 0; i < e->Count; i++) if (e->Items[i].Fd == Fd && e->Items[i].File == f) { at = (LONG)i; break; }
    if (Op == 1) {                                          /* EPOLL_CTL_ADD */
        if (at >= 0) r = -L_EEXIST;
        else {
            if (e->Count == e->Cap) {
                ULONG cap = MAX(e->Cap * 2, 32u);
                P64_EPITEM *n = ExAllocatePoolZero(NonPagedPool, cap * sizeof(P64_EPITEM), 'pE46');
                if (!n) { r = -L_ENOMEM; ExReleaseFastMutex(&e->Lock); goto out; }
                if (e->Items) { memcpy(n, e->Items, e->Count * sizeof(P64_EPITEM)); ExFreePool(e->Items); }
                e->Items = n;
                e->Cap = cap;
            }
            P64_EPITEM *it = &e->Items[e->Count++];
            it->Fd = Fd; it->File = f; it->Events = events; it->Data = data; it->Disabled = FALSE;
        }
    } else if (Op == 2) {                                   /* EPOLL_CTL_DEL */
        if (at < 0) r = -L_ENOENT; else e->Items[at] = e->Items[--e->Count];
    } else if (Op == 3) {                                   /* EPOLL_CTL_MOD */
        if (at < 0) r = -L_ENOENT;
        else { e->Items[at].Events = events; e->Items[at].Data = data; e->Items[at].Disabled = FALSE; }
    } else r = -L_EINVAL;
    ExReleaseFastMutex(&e->Lock);
out:
    if (f) P64FileRelease(f);
    P64FileRelease(ef);
    return r;
}

static LONG EpollWait(LONG EpFd, ULONGLONG Events, LONG Max, LONGLONG TimeoutNs, ULONGLONG SigMask)
{
    if (Max <= 0 || Max > 65536) return -L_EINVAL;
    if (!P64UserRange(Events, (ULONGLONG)Max * 12, TRUE)) return -L_EFAULT;
    PP64_FILE ef = P64FdGet(EpFd);
    if (!ef) return -L_EBADF;
    if (ef->Type != P64F_EPOLL) { P64FileRelease(ef); return -L_EINVAL; }
    P64_EPOLL *e = ef->Ep;
    PP64_THREAD t = P64CurrentThread();
    ULONGLONG oldMask = t->SigMask;
    if (SigMask && P64UserRange(SigMask, 8, FALSE)) { t->SavedMask = oldMask; t->RestoreMask = TRUE; t->SigMask = *(PULONGLONG)SigMask & ~(P64_SIG(9) | P64_SIG(19)); }
    ULONGLONG deadline = P64Deadline(TimeoutNs);
    PUCHAR out = ExAllocatePoolWithTag(NonPagedPool, (ULONG)Max * 12, 'pE46');
    LONG r = 0;
    if (!out) { r = -L_ENOMEM; goto done; }
    for (;;) {
        /* hold every file and wait on all of them, then look: nothing is missed in between */
        ExAcquireFastMutex(&e->Lock);
        ULONG n = e->Count;
        PP64_FILE *files = n ? ExAllocatePoolZero(NonPagedPool, n * sizeof(PP64_FILE), 'pE46') : NULL;
        P64_WAITENT *we = n ? ExAllocatePoolZero(NonPagedPool, n * sizeof(P64_WAITENT), 'pE46') : NULL;
        if (n && (!files || !we)) {
            ExReleaseFastMutex(&e->Lock);
            if (files) ExFreePool(files);
            if (we) ExFreePool(we);
            r = -L_ENOMEM;
            break;
        }
        for (ULONG i = 0; i < n; i++) { files[i] = e->Items[i].File; InterlockedIncrement(&files[i]->Refs); }
        ExReleaseFastMutex(&e->Lock);
        for (ULONG i = 0; i < n; i++) { P64_WQ *q = P64FileWq(files[i]); if (q) P64WqAdd(q, &we[i]); }
        ExAcquireFastMutex(&e->Lock);
        LONG got = 0;
        for (ULONG i = 0; i < e->Count && got < Max; i++) {
            P64_EPITEM *it = &e->Items[i];
            if (it->Disabled) continue;
            ULONG ev = P64PollFile(it->File, it->Events | POLLERR | POLLHUP) & (it->Events | POLLERR | POLLHUP);
            if (!ev) continue;
            *(PULONG)(out + got * 12) = ev;
            memcpy(out + got * 12 + 4, &it->Data, 8);
            got++;
            if (it->Events & EPOLLONESHOT) it->Disabled = TRUE;
        }
        ExReleaseFastMutex(&e->Lock);
        LONG b = 0;
        if (!got && TimeoutNs) b = P64Block(deadline, TRUE);
        for (ULONG i = 0; i < n; i++) if (we[i].Thread) P64WqDel(&we[i]);
        for (ULONG i = 0; i < n; i++) P64FileRelease(files[i]);
        if (files) ExFreePool(files);
        if (we) ExFreePool(we);
        if (got) { memcpy((PVOID)Events, out, got * 12); r = got; break; }
        if (!TimeoutNs || b == -L_ETIMEDOUT) { r = 0; break; }
        if (b == -L_EINTR) { r = b; break; }
    }
done:
    if (out) ExFreePool(out);
    if (r != -L_EINTR && SigMask) { t->SigMask = oldMask; t->RestoreMask = FALSE; }
    P64FileRelease(ef);
    return r;
}

/* ------------------------------------------------------------ the system calls */
LONGLONG P64NetSyscall(ULONG Nr, ULONGLONG *A, PBOOLEAN Handled)
{
    *Handled = TRUE;
    NetInit();
    switch (Nr) {
    case 49: case 50: case 42: case 43: case 288: case 46: case 47: case 44: case 45: case 307: case 299:
    case 48: case 51: case 52: case 54: case 55: {
        PP64_FILE f = P64FdGet((LONG)A[0]);                 /* an AF_INET socket: px64inet.c */
        if (f && f->Type == P64F_INET) { LONGLONG r = P64InetSyscall(f, Nr, A); P64FileRelease(f); return r; }
        if (f) P64FileRelease(f);
        break;
    }
    }
    switch (Nr) {
    case 41: return Socket((ULONG)A[0], (ULONG)A[1], (ULONG)A[2]);
    case 53: return Socketpair((ULONG)A[0], (ULONG)A[1], (PLONG)A[3]);
    case 49: return Bind((LONG)A[0], A[1], (ULONG)A[2]);
    case 50: return Listen((LONG)A[0], (LONG)A[1]);
    case 42: return Connect((LONG)A[0], A[1], (ULONG)A[2]);
    case 43: return Accept((LONG)A[0], A[1], A[2], 0);
    case 288: return Accept((LONG)A[0], A[1], A[2], (ULONG)A[3]);   /* accept4 */
    case 46: return SendMsg((LONG)A[0], A[1], (ULONG)A[2]);
    case 47: return RecvMsg((LONG)A[0], A[1], (ULONG)A[2]);
    case 44: case 45: {                                     /* sendto, recvfrom: one-piece messages */
        ULONGLONG iov[2] = { A[1], A[2] };
        ULONGLONG msg[7] = { A[4], Nr == 44 ? A[5] : 0, (ULONG_PTR)iov, 1, 0, 0, 0 };
        if (Nr == 45 && A[4] && A[5] && P64UserRange(A[5], 4, TRUE)) msg[1] = *(PULONG)A[5];
        /* the msghdr lives in kernel memory: P64UserRange passes it */
        LONG r = Nr == 44 ? SendMsg((LONG)A[0], (ULONG_PTR)msg, (ULONG)A[3]) : RecvMsg((LONG)A[0], (ULONG_PTR)msg, (ULONG)A[3]);
        if (Nr == 45 && r >= 0 && A[5] && P64UserRange(A[5], 4, TRUE)) *(PULONG)A[5] = (ULONG)msg[1];
        return r;
    }
    case 307: case 299: {                                   /* sendmmsg, recvmmsg: one at a time */
        LONG n = 0;
        if (!P64UserRange(A[1], A[2] * 64, TRUE)) return -L_EFAULT;
        for (ULONGLONG i = 0; i < A[2]; i++) {
            LONG r = Nr == 307 ? SendMsg((LONG)A[0], A[1] + i * 64, (ULONG)A[3]) : RecvMsg((LONG)A[0], A[1] + i * 64, (ULONG)A[3]);
            if (r < 0) return n ? n : r;
            *(PULONG)(A[1] + i * 64 + 56) = (ULONG)r;
            n++;
            if (Nr == 299) break;
        }
        return n;
    }
    case 48: return Shutdown((LONG)A[0], (LONG)A[1]);
    case 51: return SockAddr((LONG)A[0], A[1], A[2], FALSE);   /* getsockname */
    case 52: return SockAddr((LONG)A[0], A[1], A[2], TRUE);    /* getpeername */
    case 54: return SockOpt((LONG)A[0], (LONG)A[1], (LONG)A[2], A[3], A[4], FALSE);   /* setsockopt */
    case 55: return SockOpt((LONG)A[0], (LONG)A[1], (LONG)A[2], A[3], A[4], TRUE);    /* getsockopt */
    case 213: case 291: return EpollCreate(Nr == 291 ? (ULONG)A[0] : 0);
    case 233: return EpollCtl((LONG)A[0], (LONG)A[1], (LONG)A[2], A[3]);
    case 232: return EpollWait((LONG)A[0], A[1], (LONG)A[2], (LONG)A[3] < 0 ? -1 : (LONGLONG)(LONG)A[3] * 1000000, 0);
    case 281: return EpollWait((LONG)A[0], A[1], (LONG)A[2], (LONG)A[3] < 0 ? -1 : (LONGLONG)(LONG)A[3] * 1000000, A[4]);
    case 441: {                                             /* epoll_pwait2: a timespec */
        LONGLONG ns = -1;
        if (A[3]) { if (!P64UserRange(A[3], 16, FALSE)) return -L_EFAULT; ns = ((PLONGLONG)A[3])[0] * 1000000000LL + ((PLONGLONG)A[3])[1]; }
        return EpollWait((LONG)A[0], A[1], (LONG)A[2], ns, A[4]);
    }
    }
    *Handled = FALSE;
    return 0;
}
#endif
