/*
 * form.h - the form model Apex Forms Designer and Apex Forms Filler share (like InfoPath 2010's).
 *
 * A form template (.aform) is a title, a color theme and a column of controls: section headings,
 * labels, text boxes, number and date boxes, check boxes, option buttons, drop-down lists and
 * repeating tables. Each control that holds data has a field name; a filled-in form is saved
 * as XML (.axml) with an element per field, so other programs can read it.
 */
#pragma once
#include "ofc.h"

enum { FK_HEADING, FK_LABEL, FK_TEXT, FK_MULTI, FK_NUMBER, FK_DATE, FK_CHECK, FK_OPTION, FK_DROPDOWN, FK_TABLE, FK_COUNT };
extern const PCSTR FormKindNames[FK_COUNT];

#define MAX_CTLS 60
typedef struct _FCTL {
    UCHAR Kind;
    BOOLEAN Required;
    CHAR Name[40];              /* the field (none for headings and labels) */
    CHAR Label[160];
    CHAR Default[160];
    CHAR Choices[400];          /* option buttons and drop-downs: "A;B;C"; tables: the columns */
    /* laid out by FormLayout */
    RECT R;                     /* the whole control */
    RECT In;                    /* where its value goes */
} FCTL;

typedef struct _FORM {
    CHAR Title[120];
    CHAR Description[300];
    int Theme;
    FCTL C[MAX_CTLS];
    ULONG Count;
} FORM;

typedef struct _THEME { PCSTR Name; ULONG Banner, BannerText, Heading, Line; } THEME;
extern const THEME FormThemes[];
extern const ULONG FormThemeCount;

/* the values a filled-in form holds, one per control: a table's are rows split by \n, cells by \t */
typedef struct _FVALUES { PCHAR V[MAX_CTLS]; } FVALUES;

BOOLEAN FormLoad(FORM *f, PCWSTR Path);
BOOLEAN FormSave(FORM *f, PCWSTR Path);
VOID    FormSample(FORM *f, int Which);         /* 0 blank; the samples: 1 expense report, 2 travel request, 3 meeting feedback, 4 contact form */
extern const PCSTR FormSampleNames[5];
VOID    FormNewControl(FORM *f, ULONG At, UCHAR Kind);
BOOLEAN FormHasData(UCHAR Kind);
VOID    FormFreshName(FORM *f, PCSTR Base, PCHAR Out);

VOID    ValuesInit(FORM *f, FVALUES *v);         /* the defaults */
VOID    ValuesFree(FVALUES *v);
VOID    ValueSet(FVALUES *v, ULONG i, PCSTR Text);
PCSTR   ValueOf(FVALUES *v, ULONG i);
BOOLEAN ValuesSaveXml(FORM *f, FVALUES *v, PCWSTR TemplatePath, PCWSTR Path);
BOOLEAN ValuesLoadXml(FORM *f, FVALUES *v, PCWSTR Path, PWCHAR TemplateOut, ULONG Chars);   /* TemplateOut first: load f from it */
ULONG   TableRows(PCSTR v);
VOID    TableCell(PCSTR v, ULONG Row, ULONG Col, PCHAR Out, ULONG Size);
PCHAR   TableSetCell(PCSTR v, ULONG Rows, ULONG Cols, ULONG Row, ULONG Col, PCSTR Text);   /* a new string */
PCHAR   TableAddRow(PCSTR v, ULONG Cols);
PCHAR   TableDeleteRow(PCSTR v, ULONG Row);
ULONG   ChoiceCount(PCSTR c);
VOID    ChoiceText(PCSTR c, ULONG i, PCHAR Out, ULONG Size);

/* layout and painting: Width is the paper's; Design draws the designer's frames */
#define FORM_ROW 30
VOID    FormLayout(FORM *f, FVALUES *v, LONG X, LONG Y, LONG Width);
LONG    FormHeight(FORM *f);
VOID    FormPaint(PSURFACE s, FORM *f, FVALUES *v, LONG X, LONG Y, LONG Width, BOOLEAN Design, int Selected, int Hot, int Focus, int FocusPart, OFC_TEXT *Editor, BOOLEAN CaretOn, BOOLEAN ShowErrors);
/* what's at a point: the control, and the part of it (table cell: row * 32 + column; options: the choice; -1 the box) */
int     FormHit(FORM *f, FVALUES *v, LONG x, LONG y, int *Part);
RECT    FormCellRect(FORM *f, ULONG i, ULONG Row, ULONG Col);
RECT    FormAddRowRect(FORM *f, FVALUES *v, ULONG i);
BOOLEAN FormValid(FORM *f, FVALUES *v, int *First);   /* the required fields are filled and the numbers and dates are right */
BOOLEAN FieldValid(FCTL *c, PCSTR v);
