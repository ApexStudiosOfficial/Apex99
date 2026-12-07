/*
 * tls.c - TLS client connections over the kernel's TCP: TLS 1.3 (tls13.c, Milestone 31) first, and
 * TLS 1.2 (and 1.0/1.1) with BearSSL (ext/bearssl, MIT licence) for servers that don't do 1.3. Servers are checked against
 * Mozilla's root certificates (build/gen/trustanchors.c), with the clock
 * from the RTC; the host name is checked too.
 *
 * All calls block the calling thread, so they belong on worker threads (the
 * browser's), never on the desktop thread.
 */
#include "netp.h"
#include "../../ext/bearssl/bearssl.h"
#include "tls13.h"

extern const br_x509_trust_anchor NetTrustAnchors[];
extern const unsigned NetTrustAnchorCount;

typedef struct _NET_TLS {
    TLS13 *T13;                     /* a TLS 1.3 connection (then the rest is unused) */
    PNET_SOCKET Socket;
    br_ssl_client_context Client;
    br_x509_minimal_context X509;
    br_sslio_context Io;
    ULONG TimeoutMs;
    NTSTATUS SocketError;
    BOOLEAN PeerClosed;
    CHAR Error[120];
    unsigned char Buffer[BR_SSL_BUFSIZE_BIDI];
} NET_TLS;

/* BearSSL's I/O callbacks: the TCP socket underneath */
static int TlsRead(void *ctx, unsigned char *buf, size_t len)
{
    NET_TLS *t = ctx;
    ULONG got;
    NTSTATUS st = NetTcpRecv(t->Socket, buf, (ULONG)len, &got, t->TimeoutMs);
    if (!NT_SUCCESS(st)) { t->SocketError = st; return -1; }
    if (st == STATUS_IO_TIMEOUT) { t->SocketError = st; return -1; }
    if (!got) { t->PeerClosed = TRUE; return -1; }
    return (int)got;
}

static int TlsWrite(void *ctx, const unsigned char *buf, size_t len)
{
    NET_TLS *t = ctx;
    NTSTATUS st = NetTcpSend(t->Socket, buf, (ULONG)len, t->TimeoutMs);
    if (!NT_SUCCESS(st) || st == STATUS_IO_TIMEOUT) { t->SocketError = st; return -1; }
    return (int)len;
}

static PCSTR ErrorText(int e)
{
    switch (e) {
    case BR_ERR_X509_NOT_TRUSTED: return "The site's certificate isn't from an authority Apex99 trusts.";
    case BR_ERR_X509_EXPIRED: return "The site's certificate has expired (or this computer's clock is wrong).";
    case BR_ERR_X509_BAD_SERVER_NAME: return "The site's certificate is for a different name.";
    case BR_ERR_X509_TIME_UNKNOWN: return "This computer's clock isn't set, so the certificate can't be checked.";
    case BR_ERR_X509_NOT_CA: case BR_ERR_X509_BAD_SIGNATURE: case BR_ERR_X509_WRONG_KEY_TYPE:
        return "The site's certificate chain isn't valid.";
    case BR_ERR_BAD_CIPHER_SUITE: case BR_ERR_UNSUPPORTED_VERSION:
        return "The site only offers encryption Apex99 doesn't support.";
    case BR_ERR_IO: return "The connection was lost during the secure handshake.";
    default:
        if (e & BR_ERR_RECV_FATAL_ALERT) return "The site refused the secure connection.";
        return "The secure connection couldn't be set up.";
    }
}

/* days since 1 January of year 0 (proleptic Gregorian), as BearSSL counts */
static ULONG DaysFromCivil(LONG y, ULONG m, ULONG d)
{
    /* days before this year */
    LONG yy = y - 1;
    ULONG days = (ULONG)(365 * y + yy / 4 - yy / 100 + yy / 400 + 1);   /* year 0 is a leap year */
    static const USHORT before[12] = { 0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334 };
    BOOLEAN leap = (y % 4 == 0 && y % 100 != 0) || y % 400 == 0;
    days += before[m - 1] + (d - 1) + (leap && m > 2 ? 1 : 0);
    return days;
}

static VOID Seed(br_ssl_engine_context *e)
{
    ULONG s[16];
    ULONG lo, hi;
    for (int i = 0; i < 16; i++) {
        __asm__ volatile("rdtsc" : "=a"(lo), "=d"(hi));
        s[i] = lo ^ (hi << 7) ^ NetRandom() ^ (ULONG)KeQueryTickCount() * 2654435761u;
        KeStallExecutionProcessor(lo % 7 + 1);
    }
    br_ssl_engine_inject_entropy(e, s, sizeof(s));
}

/* servers that only do TLS 1.2: straight to BearSSL next time

   (a hint only: a slot rewritten while another thread reads it just costs a TLS 1.3 try) */
static CHAR Old12[16][64];
static volatile LONG Old12Next;
static VOID Old12Key(PCSTR Host, USHORT Port, PCHAR Out)
{
    _snprintf(Out, 64, "%.56s:%u", Host, Port);
}
static int FindOld12(PCSTR Host, USHORT Port)
{
    CHAR k[64];
    Old12Key(Host, Port, k);
    for (ULONG i = 0; i < ARRAYSIZE(Old12); i++) if (Old12[i][0] && !_stricmp(Old12[i], k)) return (int)i;
    return -1;
}
static VOID AddOld12(PCSTR Host, USHORT Port)
{
    ULONG slot = (ULONG)__atomic_add_fetch(&Old12Next, 1, __ATOMIC_SEQ_CST) % ARRAYSIZE(Old12);
    CHAR tmp[64];
    Old12Key(Host, Port, tmp);
    memcpy(Old12[slot], tmp, sizeof(tmp));
}

NTSTATUS NetTlsConnect(PCSTR Host, ULONG Address, USHORT Port, ULONG TimeoutMs, PNET_TLS *Out)
{
    *Out = NULL;
    NET_TLS *t = ExAllocatePoolZero(NonPagedPool, sizeof(NET_TLS), 'slTN');
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    TIME_FIELDS tf;
    BOOLEAN haveTime = HalQueryRealTimeClock(&tf);
    ULONG days = haveTime ? DaysFromCivil(tf.Year, (ULONG)tf.Month, (ULONG)tf.Day) : 0;
    ULONG secs = haveTime ? (ULONG)tf.Hour * 3600 + (ULONG)tf.Minute * 60 + (ULONG)tf.Second : 0;
    NTSTATUS st;

    /* TLS 1.3 first (Milestone 31) */
    int old12 = FindOld12(Host, Port);
    if (old12 < 0) {
        st = NetTcpConnect(Address, Port, TimeoutMs, &t->Socket);
        if (!NT_SUCCESS(st)) { ExFreePool(t); return st; }
        BOOLEAN downgrade = FALSE;
        st = Tls13Connect(Host, t->Socket, TimeoutMs, days, secs, haveTime, &t->T13, t->Error, sizeof(t->Error), &downgrade);
        if (NT_SUCCESS(st)) { *Out = t; return STATUS_SUCCESS; }
        NetTcpAbort(t->Socket);
        NetTcpClose(t->Socket);
        t->Socket = NULL;
        if (!downgrade) {
            if (st == STATUS_UNSUCCESSFUL) st = STATUS_CONNECTION_RESET;
            *Out = t;                                   /* dead, but it carries the message */
            return st;
        }
        DbgPrint("Tls: %s: no TLS 1.3 (%s), trying 1.2\n", Host, t->Error);
        AddOld12(Host, Port);
        t->Error[0] = 0;
    }

    st = NetTcpConnect(Address, Port, TimeoutMs, &t->Socket);
    if (!NT_SUCCESS(st)) { ExFreePool(t); return st; }
    t->TimeoutMs = TimeoutMs;

    br_ssl_client_init_full(&t->Client, &t->X509, NetTrustAnchors, NetTrustAnchorCount);
    if (haveTime) br_x509_minimal_set_time(&t->X509, days, secs);
    br_ssl_engine_set_buffer(&t->Client.eng, t->Buffer, sizeof(t->Buffer), 1);
    Seed(&t->Client.eng);
    if (!br_ssl_client_reset(&t->Client, Host, 0)) {
        NetTcpClose(t->Socket);
        ExFreePool(t);
        return STATUS_UNSUCCESSFUL;
    }
    br_sslio_init(&t->Io, &t->Client.eng, TlsRead, t, TlsWrite, t);
    br_sslio_flush(&t->Io);                         /* runs the handshake */
    int err = br_ssl_engine_last_error(&t->Client.eng);
    unsigned state = br_ssl_engine_current_state(&t->Client.eng);
    if (err || (state & BR_SSL_CLOSED)) {
        strncpy(t->Error, t->SocketError == STATUS_IO_TIMEOUT ? "The site didn't answer in time." : ErrorText(err),
                sizeof(t->Error) - 1);
        DbgPrint("Tls: %s: handshake failed, error %d\n", Host, err);
        if (old12 >= 0 && (err & BR_ERR_RECV_FATAL_ALERT)) Old12[old12][0] = 0;     /* it may do TLS 1.3 now: try that next time */
        st = err >= BR_ERR_X509_OK && err < 64 ? STATUS_INVALID_CERTIFICATE
           : t->SocketError ? t->SocketError : STATUS_CONNECTION_RESET;
        NetTcpAbort(t->Socket);
        NetTcpClose(t->Socket);
        /* keep the message for the caller: hand back the object so it can read it, marked dead */
        t->Socket = NULL;
        *Out = t;
        return st;
    }
    DbgPrint("Tls: %s: connected, suite %04x\n", Host, t->Client.eng.session.cipher_suite);
    *Out = t;
    return STATUS_SUCCESS;
}

PCSTR NetTlsLastError(PNET_TLS t) { return t && t->Error[0] ? t->Error : "The secure connection failed."; }

NTSTATUS NetTlsSend(PNET_TLS t, const VOID *Data, ULONG Length, ULONG TimeoutMs)
{
    if (t && t->T13) return Tls13Send(t->T13, Data, Length, TimeoutMs);
    if (!t || !t->Socket) return STATUS_CONNECTION_RESET;
    t->TimeoutMs = TimeoutMs;
    if (br_sslio_write_all(&t->Io, Data, Length) < 0 || br_sslio_flush(&t->Io) < 0)
        return t->SocketError ? t->SocketError : STATUS_CONNECTION_RESET;
    return STATUS_SUCCESS;
}

NTSTATUS NetTlsRecv(PNET_TLS t, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    *Got = 0;
    if (t && t->T13) return Tls13Recv(t->T13, Buffer, Length, Got, TimeoutMs);
    if (!t || !t->Socket) return STATUS_CONNECTION_RESET;
    t->TimeoutMs = TimeoutMs;
    int n = br_sslio_read(&t->Io, Buffer, Length);
    if (n > 0) { *Got = (ULONG)n; return STATUS_SUCCESS; }
    int err = br_ssl_engine_last_error(&t->Client.eng);
    if (t->SocketError == STATUS_IO_TIMEOUT) return STATUS_IO_TIMEOUT;
    /* a clean close_notify, or the server just closing the TCP connection (common): end of data */
    if (err == BR_ERR_OK || t->PeerClosed || err == BR_ERR_IO) return STATUS_SUCCESS;
    return STATUS_CONNECTION_RESET;
}

VOID NetTlsClose(PNET_TLS t)
{
    if (!t) return;
    if (t->T13) {
        Tls13Close(t->T13);
        NetTcpClose(t->Socket);
        ExFreePool(t);
        return;
    }
    if (t->Socket) {
        t->TimeoutMs = 500;
        br_sslio_close(&t->Io);
        NetTcpClose(t->Socket);
    }
    ExFreePool(t);
}

VOID NetTlsAbort(PNET_TLS t)
{
    if (t && t->Socket) NetTcpAbort(t->Socket);
}
