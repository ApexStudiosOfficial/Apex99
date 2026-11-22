/*
 * tls.c - TLS 1.2 (and 1.0/1.1) client connections over the kernel's TCP,
 * using BearSSL (ext/bearssl, MIT licence). Servers are checked against
 * Mozilla's root certificates (build/gen/trustanchors.c), with the clock
 * from the RTC; the host name is checked too.
 *
 * All calls block the calling thread, so they belong on worker threads (the
 * browser's), never on the desktop thread.
 */
#include "netp.h"
#include "../../ext/bearssl/bearssl.h"

extern const br_x509_trust_anchor NetTrustAnchors[];
extern const unsigned NetTrustAnchorCount;

typedef struct _NET_TLS {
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
    case BR_ERR_X509_NOT_TRUSTED: return "The site's certificate isn't from an authority ApexOS trusts.";
    case BR_ERR_X509_EXPIRED: return "The site's certificate has expired (or this computer's clock is wrong).";
    case BR_ERR_X509_BAD_SERVER_NAME: return "The site's certificate is for a different name.";
    case BR_ERR_X509_TIME_UNKNOWN: return "This computer's clock isn't set, so the certificate can't be checked.";
    case BR_ERR_X509_NOT_CA: case BR_ERR_X509_BAD_SIGNATURE: case BR_ERR_X509_WRONG_KEY_TYPE:
        return "The site's certificate chain isn't valid.";
    case BR_ERR_BAD_CIPHER_SUITE: case BR_ERR_UNSUPPORTED_VERSION:
        return "The site only offers encryption ApexOS doesn't support (it needs TLS 1.3).";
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

NTSTATUS NetTlsConnect(PCSTR Host, ULONG Address, USHORT Port, ULONG TimeoutMs, PNET_TLS *Out)
{
    *Out = NULL;
    NET_TLS *t = ExAllocatePoolZero(NonPagedPool, sizeof(NET_TLS), 'slTN');
    if (!t) return STATUS_INSUFFICIENT_RESOURCES;
    NTSTATUS st = NetTcpConnect(Address, Port, TimeoutMs, &t->Socket);
    if (!NT_SUCCESS(st)) { ExFreePool(t); return st; }
    t->TimeoutMs = TimeoutMs;

    br_ssl_client_init_full(&t->Client, &t->X509, NetTrustAnchors, NetTrustAnchorCount);
    TIME_FIELDS tf;
    if (HalQueryRealTimeClock(&tf))
        br_x509_minimal_set_time(&t->X509, DaysFromCivil(tf.Year, (ULONG)tf.Month, (ULONG)tf.Day),
                                 (ULONG)tf.Hour * 3600 + (ULONG)tf.Minute * 60 + (ULONG)tf.Second);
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
    if (!t || !t->Socket) return STATUS_CONNECTION_RESET;
    t->TimeoutMs = TimeoutMs;
    if (br_sslio_write_all(&t->Io, Data, Length) < 0 || br_sslio_flush(&t->Io) < 0)
        return t->SocketError ? t->SocketError : STATUS_CONNECTION_RESET;
    return STATUS_SUCCESS;
}

NTSTATUS NetTlsRecv(PNET_TLS t, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs)
{
    *Got = 0;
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
