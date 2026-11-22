/*
 * sheets.h - Apex Sheets' workbook: one sheet of cells, each with what was
 * typed (a number, text or a formula), its computed value and its format,
 * plus column widths and charts.
 */
#pragma once
#include "ofc.h"

#define MAX_ROWS   9999
#define MAX_COLS   256              /* A .. IV */
#define MAX_CELLS  32768
#define MAX_CHARTS 8

enum { V_EMPTY, V_NUM, V_STR, V_BOOL, V_ERR };
enum { E_NONE, E_DIV0, E_VALUE, E_REF, E_NAME, E_CIRC, E_NUM, E_NA };
enum { NF_GENERAL, NF_NUMBER, NF_CURRENCY, NF_PERCENT, NF_INTEGER, NF_COUNT };
enum { AL_AUTO, AL_LEFT, AL_CENTER, AL_RIGHT };

#define CF_BOLD      0x01
#define CF_ITALIC    0x02
#define CF_UNDERLINE 0x04
#define CF_BORDER    0x08

typedef struct _CELL {
    USHORT Row, Col;                /* 0-based; Row 0xFFFF = a free slot */
    PCHAR Input;                    /* what was typed, or NULL */
    UCHAR Kind, Err, Flags, Align, Fmt;
    double Num;
    PCHAR Str;                      /* V_STR: the text */
    ULONG Color, Fill;              /* 0 = automatic / none */
    UCHAR Family;                   /* the font: DF_* + 1, 0 = the default (Apex Body) */
    ULONG Gen;                      /* the recalculation that computed it */
    BOOLEAN Busy;                   /* being computed (to catch circles) */
} CELL;

typedef struct _CHART {
    BOOLEAN Used;
    UCHAR Kind;                     /* 0 columns, 1 lines, 2 pie */
    USHORT R1, C1, R2, C2;
    LONG X, Y, W, H;                /* in sheet pixels */
    CHAR Title[64];
} CHART;

typedef struct _VALUE {
    UCHAR T, Err;
    double N;
    PCSTR S;
} VALUE;

/* calc.c */
extern USHORT ColW[MAX_COLS];
extern CHART Charts[MAX_CHARTS];
CELL   *CellGet(ULONG Row, ULONG Col);             /* NULL if empty */
CELL   *CellMake(ULONG Row, ULONG Col);
VOID    CellClear(CELL *C, BOOLEAN Formats);
VOID    CellSetInput(CELL *C, PCSTR Text);
VOID    SheetClear(VOID);
VOID    Recalculate(VOID);
VALUE   CellValue(ULONG Row, ULONG Col);
VOID    FormatValue(CELL *C, PCHAR Out, ULONG Size);  /* how the cell shows */
VOID    FormatNumber(double N, UCHAR Fmt, PCHAR Out, ULONG Size);
BOOLEAN ParseNumber(PCSTR s, double *Out, UCHAR *Fmt);
VOID    CellName(ULONG Row, ULONG Col, PCHAR Out);   /* "B7" */
BOOLEAN ParseRef(PCSTR *s, LONG *Row, LONG *Col, BOOLEAN *AbsRow, BOOLEAN *AbsCol);
VOID    ShiftFormula(PCSTR In, LONG dRow, LONG dCol, PCHAR Out, ULONG Size);  /* relative refs move */
ULONG   CellCount(VOID);
CELL   *CellAt(ULONG Index);                        /* for walking every cell */
extern ULONG MaxRowUsed, MaxColUsed;
