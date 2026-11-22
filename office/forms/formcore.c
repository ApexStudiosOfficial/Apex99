/*
 * formcore.c - the form model, files, layout and drawing that Apex Forms Designer and
 * Apex Forms Filler share.
 */
#include "form.h"

const PCSTR FormKindNames[FK_COUNT] = { "Section Heading", "Label", "Text Box", "Multi-line Text Box", "Number Box", "Date Picker", "Check Box",
                                        "Option Button", "Drop-Down List", "Repeating Table" };
const THEME FormThemes[] = {
    { "Professional", RGB(31, 73, 125), RGB(255, 255, 255), RGB(31, 73, 125), RGB(149, 179, 215) },
    { "Spring", RGB(118, 146, 60), RGB(255, 255, 255), RGB(79, 98, 40), RGB(194, 214, 155) },
    { "Sunset", RGB(192, 80, 77), RGB(255, 255, 255), RGB(150, 54, 52), RGB(229, 184, 183) },
    { "Graphite", RGB(64, 64, 64), RGB(255, 255, 255), RGB(64, 64, 64), RGB(191, 191, 191) },
    { "Ocean", RGB(49, 133, 155), RGB(255, 255, 255), RGB(33, 89, 104), RGB(146, 205, 220) },
    { "Royal", RGB(96, 73, 122), RGB(255, 255, 255), RGB(64, 49, 82), RGB(178, 161, 199) },
};
const ULONG FormThemeCount = ARRAYSIZE(FormThemes);
const PCSTR FormSampleNames[5] = { "Blank Form", "Expense Report", "Travel Request", "Meeting Feedback", "Contact Form" };

BOOLEAN FormHasData(UCHAR Kind) { return Kind != FK_HEADING && Kind != FK_LABEL; }

/* ------------------------------------------------------------ the template */
VOID FormFreshName(FORM *f, PCSTR Base, PCHAR Out)
{
    for (int k = 1; k < 999; k++) {
        _snprintf(Out, 40, "%s%d", Base, k);
        BOOLEAN taken = FALSE;
        for (ULONG i = 0; i < f->Count; i++) if (!OfcStrICmp(f->C[i].Name, Out)) taken = TRUE;
        if (!taken) return;
    }
}
VOID FormNewControl(FORM *f, ULONG At, UCHAR Kind)
{
    if (f->Count >= MAX_CTLS) return;
    At = MIN(At, f->Count);
    memmove(&f->C[At + 1], &f->C[At], sizeof(FCTL) * (f->Count - At));
    f->Count++;
    FCTL *c = &f->C[At];
    memset(c, 0, sizeof(*c));
    c->Kind = Kind;
    static const PCSTR bases[FK_COUNT] = { "", "", "field", "notes", "number", "date", "check", "choice", "list", "items" };
    if (FormHasData(Kind)) FormFreshName(f, bases[Kind], c->Name);
    switch (Kind) {
    case FK_HEADING: strcpy(c->Label, "Section Heading"); break;
    case FK_LABEL: strcpy(c->Label, "Type a note for the people filling in the form here."); break;
    case FK_CHECK: strcpy(c->Label, "Check Box"); break;
    case FK_OPTION: strcpy(c->Label, "Option"); strcpy(c->Choices, "Option 1;Option 2;Option 3"); break;
    case FK_DROPDOWN: strcpy(c->Label, "Drop-Down List"); strcpy(c->Choices, "Choice 1;Choice 2;Choice 3"); break;
    case FK_TABLE: strcpy(c->Label, "Items"); strcpy(c->Choices, "Description;Quantity;Amount"); break;
    default: _snprintf(c->Label, sizeof(c->Label), "%s:", FormKindNames[Kind]); break;
    }
}
static FCTL *Add(FORM *f, UCHAR Kind, PCSTR Name, PCSTR Label, BOOLEAN Req, PCSTR Choices)
{
    FormNewControl(f, f->Count, Kind);
    FCTL *c = &f->C[f->Count - 1];
    if (Name) _snprintf(c->Name, sizeof(c->Name), "%s", Name);
    _snprintf(c->Label, sizeof(c->Label), "%s", Label);
    c->Required = Req;
    if (Choices) _snprintf(c->Choices, sizeof(c->Choices), "%s", Choices);
    return c;
}
VOID FormSample(FORM *f, int Which)
{
    memset(f, 0, sizeof(*f));
    switch (Which) {
    case 1:
        strcpy(f->Title, "Expense Report"); strcpy(f->Description, "Fill this in for each trip or project, and attach your receipts."); f->Theme = 0;
        Add(f, FK_HEADING, NULL, "Employee", FALSE, NULL);
        Add(f, FK_TEXT, "employeeName", "Name:", TRUE, NULL);
        Add(f, FK_TEXT, "department", "Department:", FALSE, NULL);
        Add(f, FK_TEXT, "email", "E-mail:", TRUE, NULL);
        Add(f, FK_HEADING, NULL, "Expenses", FALSE, NULL);
        Add(f, FK_TEXT, "purpose", "Business purpose:", TRUE, NULL);
        Add(f, FK_DATE, "startDate", "From:", TRUE, NULL);
        Add(f, FK_DATE, "endDate", "To:", FALSE, NULL);
        Add(f, FK_TABLE, "items", "Itemized expenses", FALSE, "Date;Description;Category;Amount");
        Add(f, FK_DROPDOWN, "currency", "Currency:", FALSE, "USD;EUR;GBP;CAD;JPY")->Default[0] = 0;
        strcpy(f->C[f->Count - 1].Default, "USD");
        Add(f, FK_CHECK, "receipts", "I have attached all my receipts", FALSE, NULL);
        Add(f, FK_MULTI, "notes", "Notes:", FALSE, NULL);
        break;
    case 2:
        strcpy(f->Title, "Travel Request"); strcpy(f->Description, "Ask for approval before you book."); f->Theme = 4;
        Add(f, FK_TEXT, "traveler", "Traveler:", TRUE, NULL);
        Add(f, FK_TEXT, "destination", "Destination:", TRUE, NULL);
        Add(f, FK_DATE, "departure", "Departure date:", TRUE, NULL);
        Add(f, FK_DATE, "return", "Return date:", TRUE, NULL);
        Add(f, FK_OPTION, "transport", "Travel by:", TRUE, "Air;Train;Car;Bus");
        Add(f, FK_NUMBER, "budget", "Estimated cost:", FALSE, NULL);
        Add(f, FK_CHECK, "hotel", "I need a hotel", FALSE, NULL);
        Add(f, FK_MULTI, "reason", "Reason for travel:", TRUE, NULL);
        break;
    case 3:
        strcpy(f->Title, "Meeting Feedback"); strcpy(f->Description, "Tell us how the meeting went: it takes a minute."); f->Theme = 1;
        Add(f, FK_TEXT, "meeting", "Meeting:", TRUE, NULL);
        Add(f, FK_DATE, "date", "Date:", FALSE, NULL);
        Add(f, FK_OPTION, "rating", "Overall, it was:", TRUE, "Excellent;Good;Fair;Poor");
        Add(f, FK_DROPDOWN, "length", "The length was:", FALSE, "Too short;About right;Too long");
        Add(f, FK_CHECK, "again", "I'd come to the next one", FALSE, NULL);
        Add(f, FK_MULTI, "comments", "Comments:", FALSE, NULL);
        break;
    case 4:
        strcpy(f->Title, "Contact Form"); strcpy(f->Description, "We'll get back to you within a day."); f->Theme = 5;
        Add(f, FK_TEXT, "name", "Your name:", TRUE, NULL);
        Add(f, FK_TEXT, "email", "E-mail:", TRUE, NULL);
        Add(f, FK_TEXT, "phone", "Phone:", FALSE, NULL);
        Add(f, FK_DROPDOWN, "topic", "Topic:", TRUE, "Sales;Support;Billing;Other");
        Add(f, FK_MULTI, "message", "Message:", TRUE, NULL);
        break;
    default:
        strcpy(f->Title, "Untitled Form"); f->Theme = 0;
        Add(f, FK_HEADING, NULL, "Click here to add a title", FALSE, NULL);
        Add(f, FK_TEXT, NULL, "Text Box:", FALSE, NULL);
        break;
    }
}

static VOID Esc(OFC_BUF *b, PCSTR s) { OfcPutEscaped(b, s, (ULONG)strlen(s)); }
BOOLEAN FormSave(FORM *f, PCWSTR Path)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, "APEXFORM 1\r\ntitle\t"); Esc(&b, f->Title); OfcPuts(&b, "\r\ndesc\t"); Esc(&b, f->Description);
    OfcPrintf(&b, "\r\ntheme\t%d\r\n", f->Theme);
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        OfcPrintf(&b, "ctl\t%u\t%u\t", c->Kind, c->Required);
        Esc(&b, c->Name); OfcPuts(&b, "\t"); Esc(&b, c->Label); OfcPuts(&b, "\t"); Esc(&b, c->Default); OfcPuts(&b, "\t"); Esc(&b, c->Choices); OfcPuts(&b, "\r\n");
    }
    NTSTATUS st = b.Failed ? STATUS_NO_MEMORY : IoWriteWholeFile(Path, b.Data, b.Len);
    OfcBufFree(&b);
    return NT_SUCCESS(st);
}
BOOLEAN FormLoad(FORM *f, PCWSTR Path)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, Path)) return FALSE;
    PCHAR line = OfcNextLine(&L);
    if (!line || strncmp(line, "APEXFORM", 8)) { OfcLinesClose(&L); return FALSE; }
    memset(f, 0, sizeof(*f));
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR p = line, k = OfcField(&p);
        if (!strcmp(k, "title")) _snprintf(f->Title, sizeof(f->Title), "%s", OfcField(&p));
        else if (!strcmp(k, "desc")) _snprintf(f->Description, sizeof(f->Description), "%s", OfcField(&p));
        else if (!strcmp(k, "theme")) { PCHAR t = OfcField(&p); f->Theme = (int)MIN((ULONG)(t[0] - '0'), FormThemeCount - 1); }
        else if (!strcmp(k, "ctl") && f->Count < MAX_CTLS) {
            FCTL *c = &f->C[f->Count++];
            PCHAR a = OfcField(&p), r = OfcField(&p);
            ULONG k = 0;
            for (PCHAR q = a; isdigit_(*q); q++) k = k * 10 + (ULONG)(*q - '0');
            c->Kind = (UCHAR)MIN(k, FK_COUNT - 1);
            c->Required = r[0] == '1';
            _snprintf(c->Name, sizeof(c->Name), "%s", OfcField(&p));
            _snprintf(c->Label, sizeof(c->Label), "%s", OfcField(&p));
            _snprintf(c->Default, sizeof(c->Default), "%s", OfcField(&p));
            _snprintf(c->Choices, sizeof(c->Choices), "%s", OfcField(&p));
        }
    }
    OfcLinesClose(&L);
    return TRUE;
}

/* ------------------------------------------------------------ values */
VOID ValueSet(FVALUES *v, ULONG i, PCSTR Text) { if (i >= MAX_CTLS) return; if (v->V[i]) ExFreePool(v->V[i]); v->V[i] = Text && *Text ? OfcStrDup(Text) : NULL; }
PCSTR ValueOf(FVALUES *v, ULONG i) { return v && i < MAX_CTLS && v->V[i] ? v->V[i] : ""; }
VOID ValuesFree(FVALUES *v) { for (ULONG i = 0; i < MAX_CTLS; i++) ValueSet(v, i, NULL); }
VOID ValuesInit(FORM *f, FVALUES *v)
{
    ValuesFree(v);
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        if (c->Kind == FK_TABLE) { ULONG n = ChoiceCount(c->Choices); CHAR row[64] = ""; for (ULONG k = 1; k < n; k++) strcat(row, "\t"); ValueSet(v, i, n > 1 ? row : " "); continue; }
        if (c->Kind == FK_DATE && !OfcStrICmp(c->Default, "today")) { CHAR d[32]; OfcDateText(OfcToday(), d, sizeof(d)); ValueSet(v, i, d); continue; }
        if (c->Kind == FK_CHECK) { ValueSet(v, i, c->Default[0] == '1' || !OfcStrICmp(c->Default, "true") ? "true" : "false"); continue; }
        ValueSet(v, i, c->Default);
    }
}
ULONG ChoiceCount(PCSTR c) { if (!*c) return 0; ULONG n = 1; for (; *c; c++) if (*c == ';') n++; return n; }
VOID ChoiceText(PCSTR c, ULONG i, PCHAR Out, ULONG Size)
{
    for (ULONG k = 0; k < i && c; k++) { c = strchr(c, ';'); if (c) c++; }
    if (!c) { Out[0] = 0; return; }
    PCSTR e = strchr(c, ';');
    _snprintf(Out, Size, "%.*s", e ? (int)(e - c) : (int)strlen(c), c);
}
ULONG TableRows(PCSTR v) { if (!v || !*v) return 0; ULONG n = 1; for (; *v; v++) if (*v == '\n') n++; return n; }
VOID TableCell(PCSTR v, ULONG Row, ULONG Col, PCHAR Out, ULONG Size)
{
    Out[0] = 0;
    for (ULONG r = 0; r < Row && v; r++) { v = strchr(v, '\n'); if (v) v++; }
    for (ULONG c = 0; c < Col && v; c++) { while (*v && *v != '\t' && *v != '\n') v++; if (*v != '\t') return; v++; }
    if (!v) return;
    ULONG n = 0;
    while (v[n] && v[n] != '\t' && v[n] != '\n') n++;
    _snprintf(Out, Size, "%.*s", (int)MIN(n, Size - 1), v);
    if (!strcmp(Out, " ")) Out[0] = 0;
}
PCHAR TableSetCell(PCSTR v, ULONG Rows, ULONG Cols, ULONG Row, ULONG Col, PCSTR Text)
{
    OFC_BUF b = { 0 };
    for (ULONG r = 0; r < Rows; r++) {
        if (r) OfcPuts(&b, "\n");
        for (ULONG c = 0; c < Cols; c++) {
            if (c) OfcPuts(&b, "\t");
            CHAR cell[300];
            if (r == Row && c == Col) _snprintf(cell, sizeof(cell), "%s", Text); else TableCell(v, r, c, cell, sizeof(cell));
            for (PCHAR p = cell; *p; p++) if (*p == '\t' || *p == '\n') *p = ' ';
            OfcPuts(&b, cell);
        }
    }
    OfcPut(&b, "", 1);
    if (b.Data && !b.Data[0]) { OfcBufFree(&b); return OfcStrDup(" "); }
    return b.Data;
}
PCHAR TableAddRow(PCSTR v, ULONG Cols)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, v && *v ? v : " ");
    OfcPuts(&b, "\n");
    for (ULONG c = 1; c < Cols; c++) OfcPuts(&b, "\t");
    OfcPut(&b, "", 1);
    return b.Data;
}
PCHAR TableDeleteRow(PCSTR v, ULONG Row)
{
    OFC_BUF b = { 0 };
    ULONG rows = TableRows(v), out = 0;
    PCSTR p = v;
    for (ULONG r = 0; r < rows && p; r++) {
        PCSTR e = strchr(p, '\n');
        ULONG n = e ? (ULONG)(e - p) : (ULONG)strlen(p);
        if (r != Row) { if (out++) OfcPuts(&b, "\n"); OfcPut(&b, p, n); }
        p = e ? e + 1 : NULL;
    }
    OfcPut(&b, "", 1);
    return b.Data;
}

/* ------------------------------------------------------------ XML */
static VOID XmlText(OFC_BUF *b, PCSTR s)
{
    for (; *s; s++) {
        if (*s == '&') OfcPuts(b, "&amp;"); else if (*s == '<') OfcPuts(b, "&lt;"); else if (*s == '>') OfcPuts(b, "&gt;"); else if (*s == '"') OfcPuts(b, "&quot;");
        else OfcPut(b, s, 1);
    }
}
static VOID XmlName(PCSTR In, PCHAR Out, ULONG Size)
{
    ULONG o = 0;
    for (; *In && o + 1 < Size; In++) if (isalpha_(*In) || (o && (isdigit_(*In) || *In == '_' || *In == '-'))) Out[o++] = *In;
    if (!o) Out[o++] = 'f';
    Out[o] = 0;
}
BOOLEAN ValuesSaveXml(FORM *f, FVALUES *v, PCWSTR TemplatePath, PCWSTR Path)
{
    OFC_BUF b = { 0 };
    CHAR tp[300];
    ShUtf16ToUtf8(tp, sizeof(tp), TemplatePath ? TemplatePath : L"", TemplatePath ? (ULONG)wcslen(TemplatePath) : 0);
    OfcPuts(&b, "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<?apex-form template=\"");
    XmlText(&b, tp);
    OfcPuts(&b, "\" title=\"");
    XmlText(&b, f->Title);
    OfcPuts(&b, "\"?>\r\n<my:myFields xmlns:my=\"http://schemas.apexos.org/forms/my\">\r\n");
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        if (!FormHasData(c->Kind)) continue;
        if (c->Kind == FK_TABLE) {
            OfcPrintf(&b, "  <my:%s>\r\n", c->Name);
            ULONG rows = TableRows(ValueOf(v, i)), cols = ChoiceCount(c->Choices);
            for (ULONG r = 0; r < rows; r++) {
                OfcPuts(&b, "    <my:item>");
                for (ULONG k = 0; k < cols; k++) {
                    CHAR col[64], el[64], cell[300];
                    ChoiceText(c->Choices, k, col, sizeof(col));
                    XmlName(col, el, sizeof(el));
                    TableCell(ValueOf(v, i), r, k, cell, sizeof(cell));
                    OfcPrintf(&b, "<my:%s>", el); XmlText(&b, cell); OfcPrintf(&b, "</my:%s>", el);
                }
                OfcPuts(&b, "</my:item>\r\n");
            }
            OfcPrintf(&b, "  </my:%s>\r\n", c->Name);
            continue;
        }
        OfcPrintf(&b, "  <my:%s>", c->Name);
        XmlText(&b, ValueOf(v, i));
        OfcPrintf(&b, "</my:%s>\r\n", c->Name);
    }
    OfcPuts(&b, "</my:myFields>\r\n");
    NTSTATUS st = b.Failed ? STATUS_NO_MEMORY : IoWriteWholeFile(Path, b.Data, b.Len);
    OfcBufFree(&b);
    return NT_SUCCESS(st);
}
static VOID XmlUnescape(PCHAR s)
{
    PCHAR o = s;
    while (*s) {
        if (*s == '&') {
            static const struct { PCSTR E; CHAR C; } e[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&apos;", '\'' } };
            BOOLEAN done = FALSE;
            for (ULONG i = 0; i < ARRAYSIZE(e) && !done; i++) { ULONG l = (ULONG)strlen(e[i].E); if (!strncmp(s, e[i].E, l)) { *o++ = e[i].C; s += l; done = TRUE; } }
            if (done) continue;
        }
        *o++ = *s++;
    }
    *o = 0;
}
/* the text between <my:Name> and </my:Name>, from p; NULL when there's no such element */
static PCHAR Element(PCSTR p, PCSTR Name, PCSTR *After)
{
    CHAR open[64], close[64];
    _snprintf(open, sizeof(open), "<my:%s>", Name);
    _snprintf(close, sizeof(close), "</my:%s>", Name);
    PCSTR a = strstr(p, open);
    if (!a) {
        /* an empty one: <my:Name/> */
        _snprintf(open, sizeof(open), "<my:%s/>", Name);
        a = strstr(p, open);
        if (a) { if (After) *After = a + strlen(open); return OfcStrDup(""); }
        return NULL;
    }
    a += strlen(open);
    PCSTR e = strstr(a, close);
    if (!e) return NULL;
    if (After) *After = e + strlen(close);
    return OfcStrDupN(a, (ULONG)(e - a));
}
BOOLEAN ValuesLoadXml(FORM *f, FVALUES *v, PCWSTR Path, PWCHAR TemplateOut, ULONG Chars)
{
    PVOID data;
    ULONG len;
    if (!NT_SUCCESS(IoReadWholeFile(Path, &data, &len))) return FALSE;
    PCHAR x = OfcStrDupN(data, len);
    ExFreePool(data);
    if (!x) return FALSE;
    if (TemplateOut) {
        PCSTR t = strstr(x, "template=\"");
        TemplateOut[0] = 0;
        if (t) {
            t += 10;
            PCSTR e = strchr(t, '"');
            PCHAR tp = OfcStrDupN(t, e ? (ULONG)(e - t) : 0);
            if (tp) { XmlUnescape(tp); OfcToWide(TemplateOut, Chars, tp, (ULONG)strlen(tp)); ExFreePool(tp); }
        }
        ExFreePool(x);
        return TRUE;
    }
    ValuesInit(f, v);
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        if (!FormHasData(c->Kind)) continue;
        PCHAR inner = Element(x, c->Name, NULL);
        if (!inner) continue;
        if (c->Kind == FK_TABLE) {
            OFC_BUF b = { 0 };
            ULONG cols = ChoiceCount(c->Choices), rows = 0;
            PCSTR p = inner, after;
            PCHAR item;
            while ((item = Element(p, "item", &after)) != NULL) {
                if (rows++) OfcPuts(&b, "\n");
                for (ULONG k = 0; k < cols; k++) {
                    CHAR col[64], el[64];
                    ChoiceText(c->Choices, k, col, sizeof(col));
                    XmlName(col, el, sizeof(el));
                    PCHAR cell = Element(item, el, NULL);
                    if (k) OfcPuts(&b, "\t");
                    if (cell) { XmlUnescape(cell); for (PCHAR q = cell; *q; q++) if (*q == '\t' || *q == '\n' || *q == '\r') *q = ' '; OfcPuts(&b, cell); ExFreePool(cell); }
                }
                ExFreePool(item);
                p = after;
            }
            OfcPut(&b, "", 1);
            ValueSet(v, i, rows ? b.Data : " ");
            OfcBufFree(&b);
        } else {
            XmlUnescape(inner);
            ValueSet(v, i, inner);
        }
        ExFreePool(inner);
    }
    ExFreePool(x);
    return TRUE;
}

/* ------------------------------------------------------------ checking */
static BOOLEAN IsNumber(PCSTR s)
{
    BOOLEAN dot = FALSE, any = FALSE;
    if (*s == '-' || *s == '$') s++;
    for (; *s; s++) {
        if (isdigit_(*s)) any = TRUE;
        else if (*s == '.' && !dot) dot = TRUE;
        else if (*s != ',' && *s != ' ') return FALSE;
    }
    return any;
}
BOOLEAN FieldValid(FCTL *c, PCSTR v)
{
    BOOLEAN empty = !*v || !strcmp(v, " ");
    if (c->Kind == FK_CHECK) return !c->Required || !strcmp(v, "true");
    if (empty) return !c->Required;
    if (c->Kind == FK_NUMBER) return IsNumber(v);
    if (c->Kind == FK_DATE) return OfcParseDate(v) != 0;
    if (c->Kind == FK_TABLE && c->Required) {
        for (PCSTR p = v; *p; p++) if (*p != '\t' && *p != '\n' && *p != ' ') return TRUE;
        return FALSE;
    }
    return TRUE;
}
BOOLEAN FormValid(FORM *f, FVALUES *v, int *First)
{
    for (ULONG i = 0; i < f->Count; i++) if (FormHasData(f->C[i].Kind) && !FieldValid(&f->C[i], ValueOf(v, i))) { if (First) *First = (int)i; return FALSE; }
    return TRUE;
}

/* ------------------------------------------------------------ layout */
#define BANNER_H 78
#define LABEL_W 190
static LONG RowsOf(FVALUES *v, ULONG i) { return MAX(1, (LONG)TableRows(ValueOf(v, i))); }
VOID FormLayout(FORM *f, FVALUES *v, LONG X, LONG Y, LONG Width)
{
    LONG y = Y + BANNER_H + 22, l = X + 30, w = Width - 60;
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        LONG ix = l + LABEL_W, iw = w - LABEL_W;
        switch (c->Kind) {
        case FK_HEADING: c->R = MakeRect(l, y + 4, w, 32); c->In = c->R; y += 42; break;
        case FK_LABEL: c->R = MakeRect(l, y, w, 24); c->In = c->R; y += 30; break;
        case FK_MULTI: c->R = MakeRect(l, y, w, 76); c->In = MakeRect(ix, y, iw, 76); y += 84; break;
        case FK_NUMBER: case FK_DATE: c->R = MakeRect(l, y, w, 26); c->In = MakeRect(ix, y, MIN(200, iw), 26); y += 34; break;
        case FK_CHECK: c->R = MakeRect(l, y, w, 26); c->In = MakeRect(ix, y + 5, 16, 16); y += 32; break;
        case FK_OPTION: { LONG n = MAX(1, (LONG)ChoiceCount(c->Choices)); c->R = MakeRect(l, y, w, n * 24 + 4); c->In = MakeRect(ix, y, iw, n * 24); y += n * 24 + 12; break; }
        case FK_TABLE: { LONG h = 26 + 26 + RowsOf(v, i) * 26 + 24; c->R = MakeRect(l, y, w, h); c->In = MakeRect(l, y + 26, w, h - 26 - 24); y += h + 10; break; }
        default: c->R = MakeRect(l, y, w, 26); c->In = MakeRect(ix, y, MIN(iw, c->Kind == FK_DROPDOWN ? 260 : iw), 26); y += 34; break;
        }
    }
}
LONG FormHeight(FORM *f) { LONG h = BANNER_H + 60; if (f->Count) h = f->C[f->Count - 1].R.bottom - (f->C[0].R.top - BANNER_H - 22) + 50; return h; }
RECT FormCellRect(FORM *f, ULONG i, ULONG Row, ULONG Col)
{
    FCTL *c = &f->C[i];
    ULONG cols = MAX(1u, ChoiceCount(c->Choices));
    LONG cw = (c->In.right - c->In.left) / (LONG)cols;
    return MakeRect(c->In.left + (LONG)Col * cw, c->In.top + 26 + (LONG)Row * 26, Col + 1 == cols ? c->In.right - c->In.left - (LONG)Col * cw : cw, 26);
}
RECT FormAddRowRect(FORM *f, FVALUES *v, ULONG i) { UNREFERENCED_PARAMETER(v); FCTL *c = &f->C[i]; return MakeRect(c->In.left, c->In.bottom + 3, 110, 20); }
int FormHit(FORM *f, FVALUES *v, LONG x, LONG y, int *Part)
{
    *Part = -1;
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        if (!PtInRect(&c->R, x, y)) continue;
        if (c->Kind == FK_OPTION) {
            for (ULONG k = 0; k < ChoiceCount(c->Choices); k++) { RECT r = MakeRect(c->In.left, c->In.top + (LONG)k * 24, c->In.right - c->In.left, 24); if (PtInRect(&r, x, y)) *Part = (int)k; }
        } else if (c->Kind == FK_TABLE) {
            RECT ar = FormAddRowRect(f, v, i);
            if (PtInRect(&ar, x, y)) *Part = 0x7FFF;
            ULONG rows = (ULONG)RowsOf(v, i), cols = ChoiceCount(c->Choices);
            for (ULONG r = 0; r < rows; r++) for (ULONG k = 0; k < cols; k++) { RECT cr = FormCellRect(f, i, r, k); if (PtInRect(&cr, x, y)) *Part = (int)(r * 32 + k); }
            /* the delete button at the end of a row */
            for (ULONG r = 0; r < rows; r++) { RECT cr = FormCellRect(f, i, r, cols - 1); RECT dr = MakeRect(cr.right - 20, cr.top + 4, 16, 18); if (PtInRect(&dr, x, y)) *Part = 0x8000 + (int)r; }
        } else if (PtInRect(&c->In, x, y)) *Part = 0;
        return (int)i;
    }
    return -1;
}

/* ------------------------------------------------------------ painting */
static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtIn(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c)
{
    RECT clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    FontDraw(s, f, r.left + 5, r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
    GdiSetClip(s, &clip);
}
static VOID Dashed(PSURFACE s, RECT r, ULONG c)
{
    for (LONG d = r.left; d < r.right; d += 4) { GdiFillRect(s, MakeRect(d, r.top, 2, 1), c); GdiFillRect(s, MakeRect(d, r.bottom - 1, 2, 1), c); }
    for (LONG d = r.top; d < r.bottom; d += 4) { GdiFillRect(s, MakeRect(r.left, d, 1, 2), c); GdiFillRect(s, MakeRect(r.right - 1, d, 1, 2), c); }
}
VOID FormPaint(PSURFACE s, FORM *f, FVALUES *v, LONG X, LONG Y, LONG Width, BOOLEAN Design, int Selected, int Hot, int Focus, int FocusPart, OFC_TEXT *Editor, BOOLEAN CaretOn, BOOLEAN ShowErrors)
{
    const THEME *t = &FormThemes[CLAMP(f->Theme, 0, (int)FormThemeCount - 1)];
    FormLayout(f, v, X, Y, Width);
    LONG h = FormHeight(f);
    GdiFillRect(s, MakeRect(X + 5, Y + 5, Width, h), ARGB(60, 0, 0, 0));
    GdiFillRect(s, MakeRect(X, Y, Width, h), RGB(255, 255, 255));
    RECT banner = MakeRect(X, Y, Width, BANNER_H);
    GdiGradientRect(s, banner, t->Banner, t->Banner);
    GdiFillRect(s, MakeRect(X, Y + BANNER_H - 6, Width, 6), t->Line);
    Txt(s, OfcFont(DF_HEADINGS, 22, FALSE, FALSE), X + 30, Y + 12, f->Title, t->BannerText);
    Txt(s, OfcFont(DF_BODY, 10, FALSE, FALSE), X + 32, Y + 48, f->Description, t->Line);
    PAPXFONT lf = OfcFont(DF_BODY, 11, FALSE, FALSE), vf = OfcFont(DF_BODY, 11, FALSE, FALSE), bf = OfcFont(DF_BODY, 11, TRUE, FALSE);
    for (ULONG i = 0; i < f->Count; i++) {
        FCTL *c = &f->C[i];
        PCSTR val = ValueOf(v, i);
        BOOLEAN bad = ShowErrors && FormHasData(c->Kind) && !FieldValid(c, val);
        if (Design && (int)i == Selected) { GdiFillRect(s, InflateRectR(c->R, 4), RGB(232, 241, 252)); GdiRoundFrame(s, InflateRectR(c->R, 4), 0, RGB(60, 120, 210)); }
        else if (Design && (int)i == Hot) Dashed(s, InflateRectR(c->R, 4), RGB(150, 170, 200));
        switch (c->Kind) {
        case FK_HEADING:
            Txt(s, OfcFont(DF_HEADINGS, 14, TRUE, FALSE), c->R.left, c->R.top + 2, c->Label, t->Heading);
            GdiFillRect(s, MakeRect(c->R.left, c->R.bottom - 3, c->R.right - c->R.left, 2), t->Line);
            continue;
        case FK_LABEL: Txt(s, OfcFont(DF_BODY, 10, FALSE, TRUE), c->R.left, c->R.top + 4, c->Label, RGB(90, 96, 108)); continue;
        case FK_TABLE: Txt(s, bf, c->R.left, c->R.top + 4, c->Label, t->Heading); break;
        case FK_CHECK: break;
        default: Txt(s, lf, c->R.left, c->R.top + 5, c->Label, RGB(30, 30, 30)); break;
        }
        if (c->Required && c->Kind != FK_CHECK) {
            LONG lw = FontMeasure(c->Kind == FK_TABLE ? bf : lf, c->Label);
            Txt(s, lf, c->R.left + lw + 3, c->R.top + 4, "*", RGB(200, 30, 30));
        }
        RECT in = c->In;
        switch (c->Kind) {
        case FK_CHECK: {
            GdiFillRect(s, in, RGB(255, 255, 255));
            GdiRoundFrame(s, in, 0, bad ? RGB(220, 40, 40) : (int)i == Hot ? RGB(229, 195, 101) : RGB(120, 128, 142));
            if (!strcmp(val, "true")) for (int q = 0; q < 8; q++) GdiFillRect(s, MakeRect(in.left + 3 + q, in.top + (q < 3 ? 6 + q : 11 - q), 2, 2), t->Banner);
            Txt(s, lf, in.right + 8, c->R.top + 5, c->Label, RGB(30, 30, 30));
            if (c->Required) Txt(s, lf, in.right + 12 + FontMeasure(lf, c->Label), c->R.top + 4, "*", RGB(200, 30, 30));
            break;
        }
        case FK_OPTION: {
            ULONG n = ChoiceCount(c->Choices);
            for (ULONG k = 0; k < n; k++) {
                CHAR ch[100];
                ChoiceText(c->Choices, k, ch, sizeof(ch));
                RECT o = MakeRect(in.left, in.top + (LONG)k * 24 + 4, 16, 16);
                GdiRoundRect(s, o, 8, RGB(255, 255, 255), RGB(232, 236, 242));
                GdiRoundFrame(s, o, 8, bad ? RGB(220, 40, 40) : RGB(120, 128, 142));
                if (!OfcStrICmp(val, ch)) GdiRoundRect(s, InflateRectR(o, -4), 4, t->Banner, t->Banner);
                Txt(s, vf, o.right + 8, o.top - 1, ch, RGB(30, 30, 30));
            }
            break;
        }
        case FK_TABLE: {
            ULONG cols = MAX(1u, ChoiceCount(c->Choices)), rows = (ULONG)RowsOf(v, i);
            for (ULONG k = 0; k < cols; k++) {
                RECT hr = MakeRect(FormCellRect(f, i, 0, k).left, in.top, FormCellRect(f, i, 0, k).right - FormCellRect(f, i, 0, k).left, 26);
                GdiFillRect(s, hr, t->Line);
                CHAR col[64];
                ChoiceText(c->Choices, k, col, sizeof(col));
                TxtIn(s, bf, hr, col, t->Heading);
                GdiFillRect(s, MakeRect(hr.right - 1, hr.top, 1, 26), RGB(255, 255, 255));
            }
            for (ULONG r = 0; r < rows; r++) for (ULONG k = 0; k < cols; k++) {
                RECT cr = FormCellRect(f, i, r, k);
                GdiFillRect(s, cr, RGB(255, 255, 255));
                GdiRoundFrame(s, cr, 0, RGB(190, 198, 210));
                if ((int)i == Focus && FocusPart == (int)(r * 32 + k) && Editor) { GdiRoundFrame(s, cr, 0, RGB(229, 195, 101)); OfcTextPaint(Editor, s, (RECT){ cr.left + 5, cr.top + 4, cr.right - 4, cr.bottom - 2 }, TRUE, CaretOn); continue; }
                CHAR cell[300];
                TableCell(val, r, k, cell, sizeof(cell));
                TxtIn(s, vf, (RECT){ cr.left, cr.top, k + 1 == cols && !Design ? cr.right - 22 : cr.right, cr.bottom }, cell, RGB(0, 0, 0));
                if (k + 1 == cols && !Design && rows > 1) {
                    /* a small x deletes the row */
                    RECT dr = MakeRect(cr.right - 18, cr.top + 7, 12, 12);
                    ULONG ink = (int)i == Hot && FocusPart != -2 ? RGB(190, 60, 50) : RGB(170, 176, 186);
                    for (int q = 0; q < 8; q++) { GdiFillRect(s, MakeRect(dr.left + 2 + q, dr.top + 2 + q, 2, 1), ink); GdiFillRect(s, MakeRect(dr.left + 9 - q, dr.top + 2 + q, 2, 1), ink); }
                }
            }
            if (bad) Dashed(s, InflateRectR(in, 2), RGB(220, 40, 40));
            RECT ar = FormAddRowRect(f, v, i);
            Txt(s, OfcFont(DF_BODY, 10, FALSE, FALSE), ar.left + 2, ar.top + 2, "+ Insert item", t->Banner);
            break;
        }
        default: {
            GdiFillRect(s, in, Design ? RGB(250, 251, 253) : RGB(255, 255, 255));
            BOOLEAN focus = (int)i == Focus && Editor;
            GdiRoundFrame(s, in, 0, focus ? RGB(229, 195, 101) : (int)i == Hot && !Design ? RGB(200, 180, 120) : RGB(160, 170, 185));
            if (bad) Dashed(s, InflateRectR(in, 1), RGB(220, 40, 40));
            RECT tr = c->Kind == FK_MULTI ? (RECT){ in.left + 5, in.top + 4, in.right - 4, in.bottom - 3 } : (RECT){ in.left + 5, in.top + 4, in.right - (c->Kind == FK_DROPDOWN || c->Kind == FK_DATE ? 24 : 4), in.bottom - 3 };
            if (focus) OfcTextPaint(Editor, s, tr, TRUE, CaretOn);
            else if (c->Kind == FK_MULTI) {
                OFC_TEXT tmp;
                OfcTextInit(&tmp, vf);
                OfcTextSet(&tmp, val, (ULONG)strlen(val));
                tmp.ReadOnly = TRUE;
                tmp.Color = RGB(0, 0, 0);
                OfcTextPaint(&tmp, s, tr, FALSE, FALSE);
                OfcTextFree(&tmp);
            } else TxtIn(s, vf, (RECT){ tr.left - 5, in.top, tr.right, in.bottom }, Design && !*val ? "" : val, RGB(0, 0, 0));
            if (c->Kind == FK_DROPDOWN) {
                RECT ar = MakeRect(in.right - 20, in.top + 1, 19, in.bottom - in.top - 2);
                GdiGradientRect(s, ar, RGB(246, 248, 251), RGB(225, 231, 240));
                for (int q = 0; q < 4; q++) GdiFillRect(s, MakeRect(ar.left + 6 + q, ar.top + 10 + q, 7 - 2 * q, 1), RGB(60, 70, 90));
            }
            if (c->Kind == FK_DATE) OfcGlyph(s, MakeRect(in.right - 22, in.top, 20, in.bottom - in.top), G_DATE, t->Banner);
            break;
        }
        }
    }
}
