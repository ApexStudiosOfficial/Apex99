/*
 * ga.h - Apex Guest Additions (GUESTADD.EXE, installed from the Apex Guest Additions disc).
 *
 * An Apex program that stays loaded: ApexOS starts it at every boot (it's installed with the
 * "startup" flag), and it talks to VirtualBox's host services through the guest device's HGCM
 * transport, which is part of ApexOS (drivers/input/vboxguest.c: it also does mouse
 * integration and auto-resize, so those work without the Guest Additions).
 */
#pragma once
#include "apexprog.h"

#define GA_MAX_SHARES 16
typedef struct { WCHAR Name[64]; WCHAR Letter; } GA_SHARE;
extern GA_SHARE GaShares[GA_MAX_SHARES];
extern ULONG GaSharedFolders;
extern ULONG ClipClient, DndClient;

BOOLEAN GaStart(VOID);                  /* FALSE: not a VirtualBox VM */
ULONG   VBoxSfMountAll(VOID);           /* vboxsf.c: every shared folder as a drive */
BOOLEAN GaDragActive(PLONG X, PLONG Y);
