/* tls13.h - TLS 1.3 client (tls13.c, Milestone 31), used by tls.c */
#pragma once
typedef struct _TLS13 TLS13;
/* on a TLS 1.2-only server, fails with *Downgrade set: start again with BearSSL's TLS 1.2 */
NTSTATUS Tls13Connect(PCSTR Host, PNET_SOCKET Socket, ULONG TimeoutMs, ULONG Days, ULONG Secs, BOOLEAN HaveTime,
                      TLS13 **Out, PCHAR Error, ULONG ErrorSize, PBOOLEAN Downgrade);
NTSTATUS Tls13Send(TLS13 *t, const VOID *Data, ULONG Length, ULONG TimeoutMs);
NTSTATUS Tls13Recv(TLS13 *t, PVOID Buffer, ULONG Length, PULONG Got, ULONG TimeoutMs);
VOID     Tls13Close(TLS13 *t);
