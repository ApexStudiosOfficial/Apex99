/*
 * netp.h - shared by the TCP/IP stack's files (not for the rest of the kernel)
 */
#pragma once
#include "../inc/apex.h"

#define GET16(p) ((USHORT)(((PUCHAR)(p))[0] << 8 | ((PUCHAR)(p))[1]))
#define GET32(p) ((ULONG)((PUCHAR)(p))[0] << 24 | (ULONG)((PUCHAR)(p))[1] << 16 | (ULONG)((PUCHAR)(p))[2] << 8 | ((PUCHAR)(p))[3])
#define PUT16(p, v) do { ((PUCHAR)(p))[0] = (UCHAR)((v) >> 8); ((PUCHAR)(p))[1] = (UCHAR)(v); } while (0)
#define PUT32(p, v) do { ((PUCHAR)(p))[0] = (UCHAR)((v) >> 24); ((PUCHAR)(p))[1] = (UCHAR)((v) >> 16); \
                         ((PUCHAR)(p))[2] = (UCHAR)((v) >> 8); ((PUCHAR)(p))[3] = (UCHAR)(v); } while (0)

extern FAST_MUTEX NetLock;
extern NET_CONFIG NetCfg;
extern PNET_ADAPTER NetAdapter;

ULONG    NetRandom(VOID);
ULONG    NetSourceFor(ULONG Dst);             /* our address as a packet to Dst sees it (127.0.0.1 for loopback) */
BOOLEAN  NetIsLocal(ULONG Dst);               /* 127.x.x.x or our own address: it never leaves the computer */
USHORT   NetChecksum(const VOID *Data, ULONG Length, ULONG Sum);
ULONG    NetPseudoSum(ULONG Src, ULONG Dst, UCHAR Proto, ULONG Length);
NTSTATUS NetSendFrame(const UCHAR *Dst, USHORT Type, PVOID Payload, ULONG Length);
NTSTATUS NetIpSend(ULONG Dst, UCHAR Proto, PVOID Payload, ULONG Length);
NTSTATUS NetUdpSend(ULONG Dst, USHORT SrcPort, USHORT DstPort, PVOID Data, ULONG Length);
VOID     NetUdpInput(ULONG Src, ULONG Dst, PUCHAR p, ULONG n);

/* tcp.c */
VOID     NetTcpInitialize(VOID);
VOID     NetTcpInput(ULONG Src, ULONG Dst, PUCHAR p, ULONG n);
VOID     NetTcpTimer(VOID);
VOID     NetTcpUnreachable(ULONG Dst, PUCHAR TcpHeader, UCHAR Code);
