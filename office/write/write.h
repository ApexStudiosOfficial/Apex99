/*
 * write.h - Apex Write's document: UTF-8 text where every byte carries a
 * character style, and every paragraph's '\n' carries the paragraph's
 * alignment, list kind and indent. The document always ends with '\n'.
 */
#pragma once
#include "ofc.h"

typedef struct _CSTYLE {
    UCHAR Family, Size;                 /* DF_*, points */
    BOOLEAN Bold, Italic, Underline, Strike;
    ULONG Color;                        /* 0 = automatic (black) */
    ULONG Back;                         /* highlight, 0 = none */
} CSTYLE;

/* paragraph attributes, on the '\n' */
#define PA_ALIGN(p)   ((p) & 3)         /* 0 left, 1 centre, 2 right, 3 justify (shown left) */
#define PA_LIST(p)    (((p) >> 2) & 3)  /* 0 none, 1 bullets, 2 numbers */
#define PA_INDENT(p)  (((p) >> 4) & 7)
#define PA_MAKE(a, l, i) ((UCHAR)((a) | ((l) << 2) | ((i) << 4)))

typedef struct _WDOC {
    PCHAR Text;
    PUSHORT Style;                      /* per byte: index into Styles */
    PUCHAR Para;                        /* per byte: meaningful on '\n' */
    ULONG Len, Cap;
} WDOC;

extern CSTYLE Styles[];
extern ULONG StyleCount;
USHORT WStyleId(const CSTYLE *S);
extern const CSTYLE DefaultStyle;

BOOLEAN WDocInit(WDOC *D);
VOID    WDocFree(WDOC *D);
BOOLEAN WDocInsert(WDOC *D, ULONG At, PCSTR Text, ULONG Len, USHORT Style, UCHAR Para);
VOID    WDocDelete(WDOC *D, ULONG At, ULONG Len);

/* rtf.c */
NTSTATUS RtfLoad(WDOC *D, PCSTR Data, ULONG Len);
BOOLEAN  RtfSave(WDOC *D, OFC_BUF *Out);
BOOLEAN  RtfLooksLikeRtf(PCSTR Data, ULONG Len);
