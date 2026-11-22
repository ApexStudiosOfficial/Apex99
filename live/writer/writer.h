/*
 * writer.h - Apex Journal Writer (WRITER.EXE, Apex Live), Milestone 32.
 *
 *   rich.c     the post's text: per-character bold, italic, underline, strike, code and links;
 *              per-paragraph styles (headings, quotes, lists, code blocks, alignment);
 *              pictures and dividers; layout, painting, the caret, undo; HTML out
 *   writer.c   the window: the Ribbon, the title and tags, Edit / Preview / HTML, the journal pane;
 *              posts (.ajp) and journals (local web sites, published to)
 */
#pragma once
#include "lv.h"

static inline LONG atoi_(PCSTR s) { LONG v = 0; BOOLEAN n = *s == '-'; if (n) s++; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return n ? -v : v; }

/* ------------------------------------------------------------ the text */
enum { RF_BOLD = 1, RF_ITALIC = 2, RF_UNDER = 4, RF_STRIKE = 8, RF_CODE = 16 };
enum { RP_NORMAL, RP_H1, RP_H2, RP_H3, RP_QUOTE, RP_BULLET, RP_NUMBER, RP_CODE, RP_COUNT };
#define RP_STYLE(p) ((p) & 15)
#define RP_ALIGN(p) (((p) >> 4) & 3)                    /* 0 left, 1 centre, 2 right */
#define RT_PICTURE '\x05'                               /* on its own paragraph: Attr.Pic says which */
#define RT_DIVIDER '\x06'                               /* a line across */

typedef struct { UCHAR F, Link, Para, Pic; } RATTR;     /* Para: on each paragraph's '\n' */
#define RT_LINKS 64
#define RT_PICS  32
typedef struct { OFC_PICTURE P; CHAR Name[64]; } RPIC;
typedef struct { ULONG Start, End; LONG Y, H, Base, X0; } RLINE;

/* how the text looks: the editor's, or a journal theme's (Preview) */
typedef struct {
    ULONG Page, Ink, Heading, Link, Quote, CodeBack, Rule;
    UCHAR Body, Head;                                   /* font families */
} RTHEME;

typedef struct {
    PCHAR Text;                 /* UTF-8; always ends with the last paragraph's '\n' */
    RATTR *Attr;
    ULONG Len, Cap;
    ULONG Caret, Anchor;
    UCHAR TypeF, TypeLink;      /* what typing makes */
    PCHAR Links[RT_LINKS];      /* [0] unused */
    RPIC *Pics[RT_PICS];
    /* layout */
    LONG Width;
    RLINE *Lines;
    ULONG LineCount, LineCap;
    LONG *Xs;                   /* each byte's x */
    LONG Height;
    BOOLEAN Dirty;
    const RTHEME *Theme;
    /* undo */
    struct { PCHAR Text; RATTR *Attr; ULONG Len, Caret; } Undo[40], Redo[40];
    ULONG UndoCount, RedoCount;
    BOOLEAN Typing;             /* the last change was typing: more typing joins it */
} RTEXT;

extern const RTHEME RtEditTheme;
VOID    RtInit(RTEXT *t);
VOID    RtFree(RTEXT *t);
VOID    RtClear(RTEXT *t);
BOOLEAN RtInsert(RTEXT *t, PCSTR s, ULONG n);           /* at the caret, replacing the selection; typing's look */
VOID    RtInsertSpecial(RTEXT *t, CHAR Kind, UCHAR Pic);  /* a picture or a divider, as its own paragraph */
VOID    RtDeleteSel(RTEXT *t);
BOOLEAN RtKey(RTEXT *t, PKEY_EVENT k);                  /* TRUE: changed or moved */
VOID    RtToggle(RTEXT *t, UCHAR Flag);                 /* bold etc.: the selection, or what typing makes */
BOOLEAN RtHas(RTEXT *t, UCHAR Flag);
VOID    RtSetPara(RTEXT *t, UCHAR Style);               /* the selection's paragraphs (toggles lists back to normal) */
VOID    RtSetAlign(RTEXT *t, UCHAR Align);
UCHAR   RtParaAt(RTEXT *t, ULONG i);
VOID    RtSetLink(RTEXT *t, PCSTR Url);                 /* NULL or "": removes */
PCSTR   RtLinkAt(RTEXT *t, ULONG i);
VOID    RtClearFormat(RTEXT *t);
VOID    RtSelectAll(RTEXT *t);
VOID    RtPickUp(RTEXT *t);                             /* after moving the caret: typing takes the look there */
BOOLEAN RtHasSel(RTEXT *t);
ULONG   RtSelText(RTEXT *t, PCHAR Out, ULONG Size);     /* plain */
int     RtAddPicture(RTEXT *t, PCWSTR File);            /* its index, or -1 */
VOID    RtPushUndo(RTEXT *t);
BOOLEAN RtUndo(RTEXT *t);
BOOLEAN RtRedo(RTEXT *t);
ULONG   RtWords(RTEXT *t);

VOID    RtLayout(RTEXT *t, LONG Width);
VOID    RtPaint(RTEXT *t, PSURFACE s, LONG X, LONG Y, BOOLEAN Focused, BOOLEAN CaretOn);
ULONG   RtHit(RTEXT *t, LONG x, LONG y);                /* x, y from the text's top left */
BOOLEAN RtCaretPos(RTEXT *t, PLONG X, PLONG Y, PLONG H);

/* the file: lines of "Para <attr> <text> <hex looks>" etc. (writer.c reads and writes the rest) */
VOID    RtSave(RTEXT *t, OFC_BUF *b);
BOOLEAN RtLoadLine(RTEXT *t, PCHAR Line);               /* a Para/Link/Pic line; FALSE: not one */
VOID    RtLoadDone(RTEXT *t);

/* HTML: the body of the post; pictures go to Folder\<Prefix>-<n>.<ext> and are linked as PicUrl<Prefix>-<n>.<ext> */
VOID    RtHtml(RTEXT *t, OFC_BUF *b, PCWSTR PicFolder, PCSTR PicPrefix, PCSTR PicUrl);
VOID    HtmlEscape(OFC_BUF *b, PCSTR s, ULONG n);
