/* rdpint.h - what Remote Desktop (rdp.c) shares with Classroom (classroom.c, Milestone 39) */
#pragma once
#pragma pack(push, 1)
typedef struct { UCHAR Type, Enc; USHORT X, Y, W, H, Pad; ULONG Length; } RDP_MSG;
#pragma pack(pop)
typedef char RDP_MSG_SIZE_CHECK[sizeof(RDP_MSG) == 16 ? 1 : -1];
#define TILE_W 64
#define TILE_H 32
BOOLEAN RdpRecvAll(PNET_SOCKET k, PVOID Out, ULONG Length, ULONG TimeoutMs);
BOOLEAN RdpRecvLine(PNET_SOCKET k, PCHAR Out, ULONG Size, ULONG TimeoutMs);
BOOLEAN RdpSendAll(PNET_SOCKET k, const VOID *Data, ULONG Length);
PCSTR   RdpIpText(ULONG a, PCHAR b);
BOOLEAN RdpGrabTile(PSURFACE Scr, PUSHORT Prev, LONG x0, LONG y0, LONG w, LONG h, PUSHORT Out);   /* RGB565; TRUE if changed */
ULONG   RdpPack(const USHORT *In, ULONG Count, PUCHAR Out);
VOID    RdpUnpack(PUCHAR In, ULONG Length, PUSHORT Out, ULONG Count);
