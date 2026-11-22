/*
 * filler.c - Apex Forms Filler, for filling in forms (like InfoPath Filler 2010).
 *
 * The New page lists the sample forms and the ones published from Apex Forms Designer
 * (Documents\Apex Forms). Type into the boxes, tick the check boxes, pick from the lists and
 * add rows to the tables; the fields that must be filled in have a red star, and Submit
 * checks them. A filled-in form saves as XML (.axml) that names its template.
 */
#include "form.h"

static SHWINDOW Win;
#define MAX_TPL 40
static PCSTR TplNames[MAX_TPL];
static CHAR TplNameBuf[MAX_TPL][80];
static WCHAR TplPath[MAX_TPL][260];
static OFC_APP App = { "Apex Forms Filler", RGB(119, 63, 155), RGB(86, 42, 116), OBS_DOCUMENT, TplNames, 0, G_FILLAPP, "Fill in forms" };

#define PAPER_W 700
static FORM Form;
static FVALUES Values;
static WCHAR Template[260];             /* where the form's template is ("" for a built-in sample) */
static int Focus = -1, FocusPart = -1, Hot = -1;
static OFC_TEXT Ed;
static BOOLEAN CaretOn = TRUE, ShowErrors;
static ULONGLONG CaretAt;
static LONG ScrollY;
static CHAR Status[260];
static OFC_DOC Doc;
static OFC_BAR Bar;

enum { ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_SUBMIT, ID_ERRORS, ID_INSROW, ID_DELROW, ID_TODAY, ID_SAVE };
enum { M_CHOICE = 2000, M_DATE = 2100 };
enum { EL_CTL = 0x10000, EL_PAPER = 3000 };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)" },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM SubmitItems[] = {
    { ID_SUBMIT, OB_BUTTON, G_SENDRECV, OF_LARGE, "Submit", 0, "Submit\nCheck the form and send it in (to Documents\\Apex Forms\\Submitted)." },
    { ID_ERRORS, OB_TOGGLE, G_SPELL, OF_LARGE, "Show\nErrors", 0, "Show Errors\nMark the fields that still need something." },
};
static const OFC_ITEM DateItems[] = { { ID_TODAY, OB_BUTTON, G_DATE, OF_LARGE, "Today", 0, "Today\nPut today's date in the date box you're in." } };
static const OFC_GROUP HomeGroups[] = { OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Submit", SubmitItems, 0), OFC_GROUP_OF("Dates", DateItems, 0) };
static const OFC_ITEM RowItems[] = {
    { ID_INSROW, OB_BUTTON, G_INSROW, OF_LARGE, "Insert\nRow", 0, "Insert Row\nA new row in the table you're in." },
    { ID_DELROW, OB_BUTTON, G_ROWDEL, OF_LARGE, "Remove\nRow", 0, "Remove Row\nThe row you're in." },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Tables", RowItems, 0) };
static const OFC_TAB Tabs[] = { OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups) };
static const OFC_ITEM Qat[] = { { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" }, { ID_SUBMIT, OB_BUTTON, G_SENDRECV, 0, "Submit", 0, "Submit" } };

/* ------------------------------------------------------------ the templates on the New page */
typedef struct { ULONG n; } TPLCTX;
static VOID EachTemplate(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    if (Folder || !OfcHasExt(Name, L".aform") || App.TemplateCount >= MAX_TPL) return;
    ULONG i = App.TemplateCount;
    WCHAR dir[260];
    OfcDataFolder(L"Apex Forms", dir, ARRAYSIZE(dir));
    ShJoinPath(TplPath[i], 260, dir, Name);
    OfcLeafUtf8(Name, TplNameBuf[i], sizeof(TplNameBuf[0]));
    PCHAR dot = strrchr(TplNameBuf[i], '.');
    if (dot) *dot = 0;
    TplNames[i] = TplNameBuf[i];
    App.TemplateCount++;
}
static VOID FindTemplates(VOID)
{
    App.TemplateCount = 0;
    for (ULONG i = 1; i < 5; i++) { TplNames[App.TemplateCount] = FormSampleNames[i]; TplPath[App.TemplateCount][0] = 0; App.TemplateCount++; }
    WCHAR dir[260];
    if (OfcDataFolder(L"Apex Forms", dir, ARRAYSIZE(dir))) OfcListFolder(dir, EachTemplate, NULL);
}

/* ------------------------------------------------------------ geometry */
static RECT Canvas(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static LONG PaperW(VOID) { RECT c = Canvas(); return MIN(PAPER_W, c.right - c.left - 32); }
static LONG PaperX(VOID) { RECT c = Canvas(); return c.left + MAX(16, (c.right - c.left - PaperW()) / 2); }
static LONG PaperY(VOID) { return Canvas().top + 20 - ScrollY; }
static VOID Layout(VOID) { FormLayout(&Form, &Values, PaperX(), PaperY(), PaperW()); }
static RECT EditRect(VOID)
{
    Layout();
    if (Focus < 0) return (RECT){ 0, 0, 0, 0 };
    FCTL *c = &Form.C[Focus];
    if (c->Kind == FK_TABLE) { RECT r = FormCellRect(&Form, (ULONG)Focus, (ULONG)FocusPart / 32, (ULONG)FocusPart % 32); return (RECT){ r.left + 5, r.top + 4, r.right - 4, r.bottom - 2 }; }
    RECT in = c->In;
    return c->Kind == FK_MULTI ? (RECT){ in.left + 5, in.top + 4, in.right - 4, in.bottom - 3 } : (RECT){ in.left + 5, in.top + 4, in.right - (c->Kind == FK_DROPDOWN || c->Kind == FK_DATE ? 24 : 4), in.bottom - 3 };
}

/* ------------------------------------------------------------ editing */
static VOID Changed(VOID) { OfcDocChanged(&Doc); }
static VOID Commit(VOID)
{
    if (Focus < 0 || (ULONG)Focus >= Form.Count) { Focus = -1; return; }
    FCTL *c = &Form.C[Focus];
    PCHAR t = OfcStrDupN(Ed.Text ? Ed.Text : "", Ed.Len);
    if (!t) return;
    if (c->Kind == FK_TABLE) {
        PCSTR v = ValueOf(&Values, (ULONG)Focus);
        CHAR old[300];
        TableCell(v, (ULONG)FocusPart / 32, (ULONG)FocusPart % 32, old, sizeof(old));
        if (strcmp(old, t)) {
            PCHAR nv = TableSetCell(v, TableRows(v), ChoiceCount(c->Choices), (ULONG)FocusPart / 32, (ULONG)FocusPart % 32, t);
            if (nv) { ValueSet(&Values, (ULONG)Focus, nv); ExFreePool(nv); Changed(); }
        }
    } else {
        if (c->Kind == FK_DATE && *t) { LONG d = OfcParseDate(t); if (d) { CHAR n[32]; OfcDateText(d, n, sizeof(n)); ExFreePool(t); t = OfcStrDup(n); if (!t) return; } }
        if (strcmp(ValueOf(&Values, (ULONG)Focus), t)) { ValueSet(&Values, (ULONG)Focus, t); Changed(); }
    }
    ExFreePool(t);
    Focus = -1;
}
static VOID Edit(int i, int Part)
{
    Commit();
    FCTL *c = &Form.C[i];
    Focus = i; FocusPart = Part;
    CHAR v[600];
    if (c->Kind == FK_TABLE) TableCell(ValueOf(&Values, (ULONG)i), (ULONG)Part / 32, (ULONG)Part % 32, v, sizeof(v));
    else _snprintf(v, sizeof(v), "%s", ValueOf(&Values, (ULONG)i));
    OfcTextSet(&Ed, v, (ULONG)strlen(v));
    Ed.SingleLine = c->Kind != FK_MULTI;
    Ed.Font = OfcFont(DF_BODY, 11, FALSE, FALSE);
    Ed.Color = RGB(0, 0, 0);
    Ed.Caret = Ed.Anchor = Ed.Len;
    Ed.ScrollY = 0;
    CaretOn = TRUE; CaretAt = ShTicks();
}
/* the next place to type: Tab and Enter */
static VOID NextField(BOOLEAN Back)
{
    int i = Focus, part = FocusPart;
    Commit();
    for (int step = 0; step < (int)Form.Count * 32 + 2; step++) {
        FCTL *c = i >= 0 ? &Form.C[i] : NULL;
        if (c && c->Kind == FK_TABLE && part >= 0) {
            ULONG cols = ChoiceCount(c->Choices), rows = TableRows(ValueOf(&Values, (ULONG)i));
            int cell = (part / 32) * (int)cols + part % 32 + (Back ? -1 : 1);
            if (cell >= 0 && cell < (int)(rows * cols)) { Edit(i, cell / (int)cols * 32 + cell % (int)cols); return; }
        }
        i += Back ? -1 : 1;
        if (i < 0 || i >= (int)Form.Count) return;
        c = &Form.C[i];
        if (c->Kind == FK_TEXT || c->Kind == FK_MULTI || c->Kind == FK_NUMBER || c->Kind == FK_DATE) { Edit(i, 0); return; }
        if (c->Kind == FK_TABLE) { ULONG cols = ChoiceCount(c->Choices); Edit(i, Back ? (int)((TableRows(ValueOf(&Values, (ULONG)i)) - 1) * 32 + cols - 1) : 0); return; }
        part = -1;
    }
}
static VOID AddRow(int i)
{
    FCTL *c = &Form.C[i];
    PCHAR nv = TableAddRow(ValueOf(&Values, (ULONG)i), ChoiceCount(c->Choices));
    if (nv) { ValueSet(&Values, (ULONG)i, nv); ExFreePool(nv); Changed(); }
    Edit(i, (int)(TableRows(ValueOf(&Values, (ULONG)i)) - 1) * 32);
}
static VOID DelRow(int i, ULONG Row)
{
    PCSTR v = ValueOf(&Values, (ULONG)i);
    if (TableRows(v) < 2) return;
    if (Focus == i) Focus = -1;
    PCHAR nv = TableDeleteRow(v, Row);
    if (nv) { ValueSet(&Values, (ULONG)i, nv[0] ? nv : " "); ExFreePool(nv); Changed(); }
}

/* ------------------------------------------------------------ painting */
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, cv = Canvas();
    if (IntersectRect(&x, &clip, &cv)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, cv, RGB(171, 178, 190));
        FormPaint(s, &Form, &Values, PaperX(), PaperY(), PaperW(), FALSE, -1, Hot, Focus, FocusPart, Focus >= 0 ? &Ed : NULL, CaretOn, ShowErrors);
        GdiSetClip(s, &clip);
    }
    CHAR left[260];
    int bad = -1;
    BOOLEAN ok = FormValid(&Form, &Values, &bad);
    if (Status[0]) _snprintf(left, sizeof(left), "%s", Status);
    else _snprintf(left, sizeof(left), "%s", ok ? "Ready" : ShowErrors ? "Fields with errors are marked with a red dashed border." : "Fields marked with a red * must be filled in.");
    Bar.DocName = Doc.Name;
    OfcPaintChrome(w, s, c, &Bar, left, Form.Title);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ files */
static BOOLEAN Save(PCWSTR File)
{
    Commit();
    if (!ValuesSaveXml(&Form, &Values, Template, File)) { OfcDocFileError(&Doc, File, STATUS_ACCESS_DENIED, TRUE); return FALSE; }
    int bad;
    if (!FormValid(&Form, &Values, &bad)) { ShowErrors = TRUE; _snprintf(Status, sizeof(Status), "Saved, but the form still has errors: it can't be submitted until they're fixed."); }
    else _snprintf(Status, sizeof(Status), "Saved %s", Doc.Name);
    return TRUE;
}
static BOOLEAN UseTemplate(PCWSTR Path)
{
    FORM *f = OfcAlloc(sizeof(FORM));
    if (!f) return FALSE;
    BOOLEAN ok = FormLoad(f, Path);
    if (ok) { Form = *f; wcsncpy(Template, Path, 259); }
    ExFreePool(f);
    return ok;
}
static BOOLEAN Load(PCWSTR File)
{
    if (OfcHasExt(File, L".aform")) {
        if (!UseTemplate(File)) { OfcDocFileError(&Doc, File, STATUS_INVALID_PARAMETER, FALSE); return FALSE; }
        ValuesInit(&Form, &Values);
        Focus = -1; ScrollY = 0; ShowErrors = FALSE; Status[0] = 0;
        return TRUE;
    }
    WCHAR tp[260];
    if (!ValuesLoadXml(&Form, &Values, File, tp, ARRAYSIZE(tp))) { OfcDocFileError(&Doc, File, STATUS_INVALID_PARAMETER, FALSE); return FALSE; }
    if (tp[0]) { if (!UseTemplate(tp)) { ShErrorBox(&Win, "Apex Forms Filler", "This form's template isn't where it was, so the form can't be opened. Ask the person who designed it to publish it again."); return FALSE; } }
    else {
        /* a built-in sample: by its title */
        CHAR title[120] = "";
        PVOID d; ULONG n;
        if (NT_SUCCESS(IoReadWholeFile(File, &d, &n))) { PCSTR t = strstr(d, "title=\""); if (t) { t += 7; PCSTR e = strchr(t, '"'); _snprintf(title, sizeof(title), "%.*s", e ? (int)(e - t) : 0, t); } ExFreePool(d); }
        int which = 0;
        for (int k = 1; k < 5; k++) if (!OfcStrICmp(FormSampleNames[k], title)) which = k;
        FormSample(&Form, which);
        Template[0] = 0;
    }
    ValuesLoadXml(&Form, &Values, File, NULL, 0);
    Focus = -1; ScrollY = 0; ShowErrors = FALSE; Status[0] = 0;
    return TRUE;
}
static VOID NewFill(LONG T)
{
    Focus = -1; ScrollY = 0; ShowErrors = FALSE; Status[0] = 0;
    if (T >= 0 && (ULONG)T < App.TemplateCount && TplPath[T][0] && UseTemplate(TplPath[T])) { ValuesInit(&Form, &Values); return; }
    FormSample(&Form, T >= 0 && T < 4 ? (int)T + 1 : 1);
    Template[0] = 0;
    ValuesInit(&Form, &Values);
}

/* ------------------------------------------------------------ commands */
static VOID Submit(VOID)
{
    Commit();
    int bad = -1;
    if (!FormValid(&Form, &Values, &bad)) {
        ShowErrors = TRUE;
        ShErrorBox(&Win, "Apex Forms Filler", "Apex Forms Filler cannot submit the form because it contains validation errors.\n\nFields with errors are marked with a red dashed border. Fill in the ones marked with a red * too.");
        Layout();
        RECT cv = Canvas();
        if (bad >= 0 && (Form.C[bad].R.top < cv.top || Form.C[bad].R.bottom > cv.bottom)) ScrollY = MAX(0, ScrollY + Form.C[bad].R.top - cv.top - 60);
        if (bad >= 0 && (Form.C[bad].Kind == FK_TEXT || Form.C[bad].Kind == FK_MULTI || Form.C[bad].Kind == FK_NUMBER || Form.C[bad].Kind == FK_DATE)) Edit(bad, 0);
        return;
    }
    WCHAR dir[260], name[200], path[300];
    OfcDataFolder(L"Apex Forms", dir, ARRAYSIZE(dir));
    ShJoinPath(dir, ARRAYSIZE(dir), dir, L"Submitted");
    OfcMakeFolder(dir);
    CHAR when[64];
    LONG y, m, d, mn = OfcNowMinutes();
    OfcDateParts(OfcToday(), &y, &m, &d);
    _snprintf(when, sizeof(when), "%04ld-%02ld-%02ld %02ld%02ld", y, m, d, mn / 60, mn % 60);
    CHAR nm[200];
    _snprintf(nm, sizeof(nm), "%s %s.axml", Form.Title, when);
    OfcToWide(name, 190, nm, (ULONG)strlen(nm));
    for (PWCHAR p = name; *p; p++) if (wcschr(L"\\/:*?\"<>|", *p)) *p = '_';
    ShJoinPath(path, ARRAYSIZE(path), dir, name);
    if (ValuesSaveXml(&Form, &Values, Template, path)) { _snprintf(Status, sizeof(Status), "Your form was submitted successfully (Documents\\Apex Forms\\Submitted\\%s).", nm); ShowErrors = FALSE; ShFilesChanged(); }
    else ShErrorBox(&Win, "Apex Forms Filler", "The form couldn't be submitted: Documents can't be written to.");
}
static VOID Execute(OFC_COMMAND *c)
{
    if (c->Kind == OFC_CMD_NEW) FindTemplates();
    if (OfcDocCommand(&Doc, c)) return;
    Status[0] = 0;
    switch (c->Id) {
    case ID_PASTE: if (Focus >= 0) { ULONG n; PCSTR t = ShGetClipboardText(&n); if (t) OfcTextInsert(&Ed, t, n); } break;
    case ID_COPY: case ID_CUT: if (Focus >= 0) { OfcTextCopy(&Ed); if (c->Id == ID_CUT) OfcTextInsert(&Ed, "", 0); } break;
    case ID_SUBMIT: Submit(); break;
    case ID_ERRORS: ShowErrors = !ShowErrors; break;
    case ID_TODAY: if (Focus >= 0 && Form.C[Focus].Kind == FK_DATE) { CHAR d[32]; OfcDateText(OfcToday(), d, sizeof(d)); OfcTextSet(&Ed, d, (ULONG)strlen(d)); Commit(); } break;
    case ID_INSROW: case ID_DELROW: {
        int t = Focus >= 0 && Form.C[Focus].Kind == FK_TABLE ? Focus : -1;
        if (t < 0) for (ULONG i = 0; i < Form.Count && t < 0; i++) if (Form.C[i].Kind == FK_TABLE) t = (int)i;
        if (t < 0) { _snprintf(Status, sizeof(Status), "This form has no tables."); break; }
        if (c->Id == ID_INSROW) AddRow(t);
        else DelRow(t, Focus == t ? (ULONG)FocusPart / 32 : TableRows(ValueOf(&Values, (ULONG)t)) - 1);
        break;
    }
    case ID_SAVE: OfcDocSave(&Doc); break;
    }
    ShInvalidateWindow(&Win);
}
static VOID GetState(int Id, OFC_STATE *s)
{
    switch (Id) {
    case ID_ERRORS: s->Checked = ShowErrors; break;
    case ID_TODAY: s->Disabled = Focus < 0 || Form.C[Focus].Kind != FK_DATE; break;
    case ID_CUT: case ID_COPY: s->Disabled = Focus < 0; break;
    }
}
static CHAR InfoBuf[500];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet", tpl[260] = "Built in";
    if (Doc.Path[0]) ShUtf16ToUtf8(where, sizeof(where), Doc.Path, (ULONG)wcslen(Doc.Path));
    if (Template[0]) ShUtf16ToUtf8(tpl, sizeof(tpl), Template, (ULONG)wcslen(Template));
    int bad;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Form\t%s\nTemplate\t%s\nLocation\t%s\nErrors\t%s", Form.Title, tpl, where, FormValid(&Form, &Values, &bad) ? "None: it can be submitted" : "Some fields still need something");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT cv = Canvas();
    if (!PtInRect(&cv, x, y)) return 0;
    Layout();
    int part;
    int i = FormHit(&Form, &Values, x, y, &part);
    if (i < 0) return EL_PAPER;
    int code = part == 0x7FFF ? 1200 : part >= 0x8000 ? 1300 + (part - 0x8000) : part + 2;
    return EL_CTL + (code << 6) + i;                 /* below the Ribbon's own numbers */
}
#define EL_END (EL_CTL + (2048 << 6))
static VOID Decode(int id, int *i, int *part)
{
    int v = id - EL_CTL, code = v >> 6;
    *i = v & 63;
    *part = code == 1200 ? 0x7FFF : code >= 1300 ? 0x8000 + code - 1300 : code - 2;
}
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    Status[0] = 0;
    if (id >= EL_CTL && id < EL_END) {
        int part;
        Layout();
        int i = FormHit(&Form, &Values, x, y, &part);
        if (i < 0 || (ULONG)i >= Form.Count) return;
        FCTL *ct = &Form.C[i];
        switch (ct->Kind) {
        case FK_TEXT: case FK_MULTI: case FK_NUMBER:
            if (part < 0) break;
            if (Focus != i) Edit(i, 0);
            OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl);
            break;
        case FK_DATE:
            if (part < 0) break;
            if (x >= ct->In.right - 24) { Commit(); Focus = -1; static PCSTR const m[] = { "Today", "Tomorrow", "In a week", "Clear" }; OfcMenu(w, ct->In.right - 22, ct->In.bottom, m, 4, M_DATE + i * 4, -1); break; }
            if (Focus != i) Edit(i, 0);
            OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl);
            break;
        case FK_CHECK: if (part >= 0 || x < ct->In.right + 200) { Commit(); ValueSet(&Values, (ULONG)i, strcmp(ValueOf(&Values, (ULONG)i), "true") ? "true" : "false"); Changed(); } break;
        case FK_OPTION: if (part >= 0) { CHAR ch[100]; Commit(); ChoiceText(ct->Choices, (ULONG)part, ch, sizeof(ch)); ValueSet(&Values, (ULONG)i, ch); Changed(); } break;
        case FK_DROPDOWN:
            if (part < 0) break;
            {
                Commit();
                static CHAR buf[24][100];
                static PCSTR names[24];
                ULONG n = MIN(ChoiceCount(ct->Choices), 24u);
                int cur = -1;
                for (ULONG k = 0; k < n; k++) { ChoiceText(ct->Choices, k, buf[k], 100); names[k] = buf[k]; if (!OfcStrICmp(buf[k], ValueOf(&Values, (ULONG)i))) cur = (int)k; }
                OfcMenu(w, ct->In.left, ct->In.bottom, names, n, M_CHOICE + i * 32, cur);
            }
            break;
        case FK_TABLE:
            if (part == 0x7FFF) { AddRow(i); break; }
            if (part >= 0x8000) { DelRow(i, (ULONG)(part - 0x8000)); break; }
            if (part >= 0) {
                if (Focus != i || FocusPart != part) Edit(i, part);
                OfcTextClick(&Ed, EditRect(), x, y, FALSE, Dbl);
            }
            break;
        }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_PAPER) { Commit(); ShInvalidateWindow(w); return; }
    if (id > 0) {
        Commit();
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
}
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(id);
    if (Phase == DRAG_BEGIN || Focus < 0) return;
    OfcTextDrag(&Ed, EditRect(), x, y);
    ShInvalidateWindow(w);
}
static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_DATE && Cmd < M_DATE + MAX_CTLS * 4) {
        int i = (Cmd - M_DATE) / 4, k = (Cmd - M_DATE) % 4;
        CHAR d[32] = "";
        if (k < 3) OfcDateText(OfcToday() + (k == 1 ? 1 : k == 2 ? 7 : 0), d, sizeof(d));
        ValueSet(&Values, (ULONG)i, d);
        Changed();
    } else if (Cmd >= M_CHOICE && Cmd < M_CHOICE + MAX_CTLS * 32) {
        int i = (Cmd - M_CHOICE) / 32, k = (Cmd - M_CHOICE) % 32;
        CHAR ch[100];
        ChoiceText(Form.C[i].Choices, (ULONG)k, ch, sizeof(ch));
        ValueSet(&Values, (ULONG)i, ch);
        Changed();
    }
    ShInvalidateWindow(w);
}
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    if (k->Ctrl && k->Code == 0x1F) { Commit(); OfcDocSave(&Doc); return; }
    if (k->Ctrl && k->Code == 0x18) { OfcDocOpen(&Doc, NULL); return; }
    if (k->Ctrl && k->Code == 0x2F) { OFC_COMMAND c = { OFC_CMD_ITEM, ID_PASTE, -1 }; Execute(&c); return; }
    if (k->Ctrl && k->Code == 0x2E) { OFC_COMMAND c = { OFC_CMD_ITEM, ID_COPY, -1 }; Execute(&c); return; }
    if (k->Code == 0x0F || k->Ch == '\t') { NextField(k->Shift); ShInvalidateWindow(w); return; }
    if (Focus < 0) {
        if (k->Ch == '\n' || ((UCHAR)k->Ch >= 32)) { NextField(FALSE); if (Focus >= 0 && (UCHAR)k->Ch >= 32) OfcTextKey(&Ed, k); ShInvalidateWindow(w); }
        return;
    }
    if (k->Code == 0x01) { Focus = -1; ShInvalidateWindow(w); return; }
    if (k->Ch == '\n' && Ed.SingleLine) {
        BOOLEAN table = Form.C[Focus].Kind == FK_TABLE;
        int i = Focus;
        ULONG row = (ULONG)FocusPart / 32;
        if (table && row + 1 == TableRows(ValueOf(&Values, (ULONG)i))) { Commit(); AddRow(i); }
        else NextField(FALSE);
        ShInvalidateWindow(w);
        return;
    }
    OfcTextKey(&Ed, k);
    if (OfcTextChanged(&Ed)) Changed();
    CaretOn = TRUE; CaretAt = ShTicks();
    ShInvalidateWindow(w);
}
static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT cv = Canvas();
    Layout();
    ScrollY = CLAMP(ScrollY - Delta * 60, 0, MAX(0, FormHeight(&Form) + 40 - (cv.bottom - cv.top)));
    ShInvalidateWindow(w);
}
static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    int i = -1, part;
    if (w->Hot >= EL_CTL && w->Hot < EL_END) Decode(w->Hot, &i, &part);
    if (i != Hot) { Hot = i; ShInvalidateWindow(w); }
    if (Focus >= 0 && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
}
static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); Commit(); return OfcDocQueryClose(&Doc); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Ed, NULL);
        FindTemplates();
        Doc = (OFC_DOC){ &Win, &Bar, L".axml", "Apex Forms (.axml)", "Form", NewFill, Load, Save };
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"FILLER16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(900, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 600;
        Win.MinH = 420;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
        /* with nothing to open, start where InfoPath Filler does: on the New page */
        if (!Args->Document) { Bar.Backstage = TRUE; Bar.BsPage = 6; }
    }
    if (Args->Document) {
        if (OfcHasExt(Args->Document, L".aform")) {
            /* a template: a new form from it, not the template itself */
            if (UseTemplate(Args->Document)) { ValuesInit(&Form, &Values); Doc.Path[0] = 0; _snprintf(Doc.Name, sizeof(Doc.Name), "%s", Form.Title); Doc.Modified = FALSE; OfcDocTitle(&Doc); Bar.Backstage = FALSE; }
        } else OfcDocOpen(&Doc, Args->Document);
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
