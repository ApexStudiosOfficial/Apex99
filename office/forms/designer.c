/*
 * designer.c - Apex Forms Designer, for making forms (like InfoPath Designer 2010).
 *
 * The form shows as it will look, with the controls added from the Ribbon; pick one and the
 * Properties tab sets its field name, label, default value, choices and whether it must be
 * filled in. The Fields pane lists the data the form collects. Preview opens the form in
 * Apex Forms Filler; Publish puts it in Documents\Apex Forms, where Filler finds it.
 */
#include "form.h"

static SHWINDOW Win;
static const OFC_APP App = { "Apex Forms Designer", RGB(119, 63, 155), RGB(86, 42, 116), OBS_DOCUMENT, FormSampleNames, 5, G_FORMSAPP,
                             "Design forms that collect information" };

#define PANE_W 230
#define PAPER_W 700
static FORM Form;
static FVALUES Values;
static int Sel = -1;
static LONG ScrollY;
static CHAR Status[200];
static OFC_DOC Doc;
static OFC_BAR Bar;
static WCHAR ExeFolder[260];

enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_TEXT, ID_MULTI, ID_NUMBER, ID_DATE, ID_CHECK, ID_OPTION, ID_DROPDOWN, ID_TABLE, ID_HEADING, ID_LABEL,
    ID_UP, ID_DOWN, ID_DELETE, ID_PREVIEW, ID_PUBLISH, ID_THEME, ID_TITLE, ID_DESC, ID_FIELDNAME, ID_CTLLABEL, ID_REQUIRED, ID_DEFAULT, ID_CHOICES,
    ID_CHANGE, ID_CTX_PROPS,
};
enum { M_THEME = 2000, M_CHANGE = 2100 };
enum { EL_CTL = 3000, EL_FIELD = 3200, EL_PAPER = 3400 };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)\nPaste the control you copied." },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM CtlItems[] = {
    { ID_TEXT, OB_BUTTON, G_TEXTFIELD, 0, "Text Box", 0, "Text Box\nA line of text." },
    { ID_MULTI, OB_BUTTON, G_TEXTBOX, OF_ROW, "Multi-line", 0, "Multi-line Text Box\nA few lines of text." },
    { ID_NUMBER, OB_BUTTON, G_NUMBERFIELD, OF_ROW, "Number", 0, "Number Box\nOnly numbers are allowed." },
    { ID_DATE, OB_BUTTON, G_DATE, OF_COL, "Date Picker", 0, "Date Picker\nA date." },
    { ID_CHECK, OB_BUTTON, G_CHECKBOX, OF_ROW, "Check Box", 0, "Check Box\nYes or no." },
    { ID_OPTION, OB_BUTTON, G_OPTION, OF_ROW, "Option Button", 0, "Option Button\nOne of a few choices." },
    { ID_DROPDOWN, OB_BUTTON, G_DROPDOWN, OF_COL, "Drop-Down List", 0, "Drop-Down List\nOne of a list of choices." },
    { ID_TABLE, OB_BUTTON, G_TABLE, OF_ROW, "Repeating Table", 0, "Repeating Table\nAs many rows as the person needs: items, people, dates." },
    { ID_HEADING, OB_BUTTON, G_HEADING, OF_ROW, "Section Heading", 0, "Section Heading\nA title for a part of the form." },
};
static const OFC_ITEM LabelItems[] = { { ID_LABEL, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Label", 0, "Label\nA note for the people filling in the form." } };
static const OFC_ITEM ArrItems[] = {
    { ID_UP, OB_BUTTON, G_UP, 0, "Move Up", 0, "Move Up (Ctrl+Up)" },
    { ID_DOWN, OB_BUTTON, G_DOWN, OF_ROW, "Move Down", 0, "Move Down (Ctrl+Down)" },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_ROW, "Delete", 0, "Delete (Del)\nRemove the control, and its field." },
};
static const OFC_ITEM FormItems[] = {
    { ID_PREVIEW, OB_BUTTON, G_PREVIEW, OF_LARGE, "Preview", 0, "Preview (F5)\nFill the form in, in Apex Forms Filler." },
    { ID_PUBLISH, OB_BUTTON, G_PUBLISH, OF_LARGE, "Publish", 0, "Quick Publish\nMake the form available to fill in, in Documents\\Apex Forms." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Controls", CtlItems, 0), OFC_GROUP_OF("Text", LabelItems, 0),
    OFC_GROUP_OF("Arrange", ArrItems, 0), OFC_GROUP_OF("Form", FormItems, 0),
};
static const OFC_ITEM ThemeItems[] = { { ID_THEME, OB_MENU, G_THEME, OF_LARGE, "Themes", 0, "Themes\nThe form's colors." } };
static const OFC_ITEM TitleItems[] = {
    { ID_TITLE, OB_BUTTON, G_HEADING, OF_LARGE, "Form\nTitle", 0, "Form Title\nThe name at the top of the form." },
    { ID_DESC, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Description", 0, "Description\nThe line under the title." },
};
static const OFC_GROUP DesignGroups[] = { OFC_GROUP_OF("Themes", ThemeItems, 0), OFC_GROUP_OF("Title", TitleItems, 0) };
static const OFC_ITEM PropItems[] = {
    { ID_FIELDNAME, OB_BUTTON, G_FIELD, OF_LARGE, "Field\nName", 0, "Field Name\nWhat the data is called when the form is saved." },
    { ID_CTLLABEL, OB_BUTTON, G_TEXTBOX, OF_LARGE, "Label", 0, "Label\nThe words beside the control." },
    { ID_REQUIRED, OB_TOGGLE, G_STAR, OF_LARGE, "Cannot Be\nBlank", 0, "Cannot Be Blank\nThe form can't be saved until this is filled in." },
    { ID_DEFAULT, OB_BUTTON, G_FIELD, OF_LARGE, "Default\nValue", 0, "Default Value\nWhat's in it to start with. A date picker can start with Today." },
    { ID_CHOICES, OB_BUTTON, G_LIST, OF_LARGE, "Edit\nChoices", 0, "Edit Choices\nThe choices of a list or option buttons, or a table's columns." },
    { ID_CHANGE, OB_MENU, G_DESIGN, OF_LARGE, "Change\nControl", 0, "Change Control\nMake it another kind of control, keeping its field." },
};
static const OFC_GROUP PropGroups[] = { OFC_GROUP_OF("Properties", PropItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Page Design", DesignGroups),
    { "Properties", PropGroups, ARRAYSIZE(PropGroups), ID_CTX_PROPS, "Control Tools", RGB(222, 168, 60) },
};
static const OFC_ITEM Qat[] = {
    { ID_PREVIEW, OB_BUTTON, G_PREVIEW, 0, "Preview", 0, "Preview (F5)" },
    { ID_PUBLISH, OB_BUTTON, G_PUBLISH, 0, "Quick Publish", 0, "Quick Publish" },
};

static FCTL *SelCtl(VOID) { return Sel >= 0 && (ULONG)Sel < Form.Count ? &Form.C[Sel] : NULL; }
static VOID Changed(VOID) { ValuesInit(&Form, &Values); OfcDocChanged(&Doc); }

/* ------------------------------------------------------------ geometry */
static RECT Canvas(VOID) { RECT c = OfcContentRect(&Bar, ShClientRect(&Win)); c.right -= PANE_W; return c; }
static RECT Pane(VOID) { RECT c = OfcContentRect(&Bar, ShClientRect(&Win)); c.left = c.right - PANE_W; return c; }
static LONG PaperX(VOID) { RECT c = Canvas(); return c.left + MAX(16, (c.right - c.left - PAPER_W) / 2); }
static LONG PaperW(VOID) { RECT c = Canvas(); return MIN(PAPER_W, c.right - c.left - 32); }
static LONG PaperY(VOID) { return Canvas().top + 20 - ScrollY; }

/* ------------------------------------------------------------ painting */
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, cv = Canvas(), pane = Pane();
    if (IntersectRect(&x, &clip, &cv)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, cv, RGB(171, 178, 190));
        int hot = w->Hot >= EL_CTL && w->Hot < EL_CTL + MAX_CTLS ? w->Hot - EL_CTL : -1;
        FormPaint(s, &Form, &Values, PaperX(), PaperY(), PaperW(), TRUE, Sel, hot, -1, -1, NULL, FALSE, FALSE);
        GdiSetClip(s, &clip);
    }
    if (IntersectRect(&x, &clip, &pane)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, pane, RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(pane.left, pane.top, 1, pane.bottom - pane.top), RGB(160, 168, 180));
        RECT h = MakeRect(pane.left + 1, pane.top, PANE_W - 1, 28);
        GdiGradientRect(s, h, RGB(232, 237, 245), RGB(213, 222, 236));
        FontDraw(s, Apxw.FontUiBold, h.left + 10, h.top + 6 + Apxw.FontUiBold->Ascent, "Fields", RGB(30, 57, 91));
        FontDraw(s, Apxw.FontSmall, pane.left + 12, pane.top + 36 + Apxw.FontSmall->Ascent, "Drag-free: pick a field to find its control.", RGB(110, 116, 126));
        LONG y = pane.top + 58;
        OfcGlyph(s, MakeRect(pane.left + 8, y, 18, 22), G_FOLDER, RGB(200, 160, 40));
        FontDraw(s, Apxw.FontUi, pane.left + 30, y + 4 + Apxw.FontUi->Ascent, "myFields", RGB(20, 20, 20));
        y += 24;
        for (ULONG i = 0; i < Form.Count; i++) {
            FCTL *ct = &Form.C[i];
            if (!FormHasData(ct->Kind)) continue;
            RECT r = MakeRect(pane.left + 18, y, PANE_W - 26, 22);
            if ((int)i == Sel) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == EL_FIELD + (int)i) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(r.left + 2, r.top, 18, 22), ct->Kind == FK_TABLE ? G_FOLDER : G_FIELD, ct->Kind == FK_TABLE ? RGB(200, 160, 40) : RGB(90, 120, 170));
            CHAR t[80];
            _snprintf(t, sizeof(t), "%s%s", ct->Name, ct->Required ? " *" : "");
            FontDraw(s, Apxw.FontUi, r.left + 24, r.top + 4 + Apxw.FontUi->Ascent, t, RGB(20, 20, 20));
            y += 23;
            if (ct->Kind == FK_TABLE) for (ULONG k = 0; k < ChoiceCount(ct->Choices); k++) {
                CHAR col[64];
                ChoiceText(ct->Choices, k, col, sizeof(col));
                OfcGlyph(s, MakeRect(r.left + 20, y, 18, 20), G_FIELD, RGB(120, 140, 180));
                FontDraw(s, Apxw.FontSmall, r.left + 42, y + 4 + Apxw.FontSmall->Ascent, col, RGB(60, 60, 60));
                y += 20;
            }
        }
        FCTL *sc = SelCtl();
        if (sc) {
            y += 14;
            GdiFillRect(s, MakeRect(pane.left + 10, y, PANE_W - 20, 1), RGB(200, 208, 220));
            y += 8;
            CHAR t[200];
            FontDraw(s, Apxw.FontUiBold, pane.left + 12, y + Apxw.FontUiBold->Ascent, FormKindNames[sc->Kind], RGB(30, 57, 91));
            y += 22;
            if (FormHasData(sc->Kind)) {
                _snprintf(t, sizeof(t), "Field: %s", sc->Name);
                FontDraw(s, Apxw.FontSmall, pane.left + 12, y + Apxw.FontSmall->Ascent, t, RGB(60, 60, 60)); y += 17;
                _snprintf(t, sizeof(t), "Cannot be blank: %s", sc->Required ? "Yes" : "No");
                FontDraw(s, Apxw.FontSmall, pane.left + 12, y + Apxw.FontSmall->Ascent, t, RGB(60, 60, 60)); y += 17;
                if (sc->Default[0]) { _snprintf(t, sizeof(t), "Default: %s", sc->Default); FontDraw(s, Apxw.FontSmall, pane.left + 12, y + Apxw.FontSmall->Ascent, t, RGB(60, 60, 60)); y += 17; }
            }
        }
        GdiSetClip(s, &clip);
    }
    CHAR left[200];
    ULONG fields = 0;
    for (ULONG i = 0; i < Form.Count; i++) if (FormHasData(Form.C[i].Kind)) fields++;
    _snprintf(left, sizeof(left), "%s", Status[0] ? Status : "");
    if (!Status[0]) _snprintf(left, sizeof(left), "Controls: %lu     Fields: %lu", Form.Count, fields);
    Bar.DocName = Doc.Name;
    OfcPaintChrome(w, s, c, &Bar, left, "Design view");
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ files */
static BOOLEAN Save(PCWSTR File)
{
    if (!FormSave(&Form, File)) { OfcDocFileError(&Doc, File, STATUS_ACCESS_DENIED, TRUE); return FALSE; }
    _snprintf(Status, sizeof(Status), "Saved %s", Doc.Name);
    return TRUE;
}
static BOOLEAN Load(PCWSTR File)
{
    FORM *f = OfcAlloc(sizeof(FORM));
    if (!f) return FALSE;
    if (!FormLoad(f, File)) { ExFreePool(f); OfcDocFileError(&Doc, File, STATUS_INVALID_PARAMETER, FALSE); return FALSE; }
    Form = *f;
    ExFreePool(f);
    ValuesInit(&Form, &Values);
    Sel = -1; ScrollY = 0; Status[0] = 0;
    return TRUE;
}
static VOID NewForm(LONG T) { FormSample(&Form, (int)T); ValuesInit(&Form, &Values); Sel = -1; ScrollY = 0; Status[0] = 0; }

/* ------------------------------------------------------------ commands */
static FCTL ClipCtl;
static BOOLEAN HaveClip;
static int AskWhat;
static VOID Answer(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text) return;
    FCTL *c = SelCtl();
    switch (AskWhat) {
    case ID_TITLE: _snprintf(Form.Title, sizeof(Form.Title), "%s", Text); break;
    case ID_DESC: _snprintf(Form.Description, sizeof(Form.Description), "%s", Text); break;
    case ID_FIELDNAME:
        if (!c) return;
        {
            CHAR n[40];
            ULONG o = 0;
            for (PCSTR p = Text; *p && o < 39; p++) if (isalpha_(*p) || (o && (isdigit_(*p) || *p == '_'))) n[o++] = *p;
            n[o] = 0;
            if (!o) { ShErrorBox(&Win, "Apex Forms Designer", "A field name has to start with a letter, and can have letters, numbers and _ in it."); return; }
            for (ULONG i = 0; i < Form.Count; i++) if (&Form.C[i] != c && !OfcStrICmp(Form.C[i].Name, n)) { ShErrorBox(&Win, "Apex Forms Designer", "Another field already has that name."); return; }
            strcpy(c->Name, n);
        }
        break;
    case ID_CTLLABEL: if (c) _snprintf(c->Label, sizeof(c->Label), "%s", Text); break;
    case ID_DEFAULT: if (c) _snprintf(c->Default, sizeof(c->Default), "%s", Text); break;
    case ID_CHOICES:
        if (!c) return;
        _snprintf(c->Choices, sizeof(c->Choices), "%s", Text);
        for (PCHAR p = c->Choices; *p; p++) if (*p == ',') *p = ';';
        break;
    }
    Changed();
    ShInvalidateWindow(&Win);
}
static VOID Ask(int What, PCSTR Title, PCSTR Prompt, PCSTR Initial) { AskWhat = What; ShInputBox(&Win, Title, Prompt, Initial, "OK", NULL, FALSE, Answer, NULL); }
static VOID Insert(UCHAR Kind)
{
    if (Form.Count >= MAX_CTLS) { ShErrorBox(&Win, "Apex Forms Designer", "The form has as many controls as it can hold."); return; }
    ULONG at = Sel >= 0 ? (ULONG)Sel + 1 : Form.Count;
    FormNewControl(&Form, at, Kind);
    Sel = (int)at;
    Changed();
}
static VOID PublishPath(PWCHAR Out, ULONG Chars)
{
    WCHAR dir[260], name[140];
    OfcDataFolder(L"Apex Forms", dir, ARRAYSIZE(dir));
    OfcToWide(name, 120, Form.Title, (ULONG)strlen(Form.Title));
    for (PWCHAR p = name; *p; p++) if (wcschr(L"\\/:*?\"<>|", *p)) *p = '_';
    wcscat(name, L".aform");
    ShJoinPath(Out, Chars, dir, name);
}
static VOID Execute(OFC_COMMAND *c)
{
    if (OfcDocCommand(&Doc, c)) return;
    RECT r = c->Anchor;
    FCTL *sc = SelCtl();
    Status[0] = 0;
    switch (c->Id) {
    case ID_TEXT: Insert(FK_TEXT); break;
    case ID_MULTI: Insert(FK_MULTI); break;
    case ID_NUMBER: Insert(FK_NUMBER); break;
    case ID_DATE: Insert(FK_DATE); break;
    case ID_CHECK: Insert(FK_CHECK); break;
    case ID_OPTION: Insert(FK_OPTION); break;
    case ID_DROPDOWN: Insert(FK_DROPDOWN); break;
    case ID_TABLE: Insert(FK_TABLE); break;
    case ID_HEADING: Insert(FK_HEADING); break;
    case ID_LABEL: Insert(FK_LABEL); break;
    case ID_COPY: case ID_CUT:
        if (!sc) break;
        ClipCtl = *sc; HaveClip = TRUE;
        if (c->Id == ID_CUT) goto del;
        break;
    case ID_PASTE:
        if (HaveClip && Form.Count < MAX_CTLS) {
            ULONG at = Sel >= 0 ? (ULONG)Sel + 1 : Form.Count;
            FormNewControl(&Form, at, ClipCtl.Kind);
            CHAR keep[40];
            strcpy(keep, Form.C[at].Name);
            Form.C[at] = ClipCtl;
            strcpy(Form.C[at].Name, keep);             /* a field name of its own */
            Sel = (int)at;
            Changed();
        }
        break;
    case ID_UP: if (Sel > 0) { FCTL t = Form.C[Sel]; Form.C[Sel] = Form.C[Sel - 1]; Form.C[Sel - 1] = t; Sel--; Changed(); } break;
    case ID_DOWN: if (Sel >= 0 && (ULONG)Sel + 1 < Form.Count) { FCTL t = Form.C[Sel]; Form.C[Sel] = Form.C[Sel + 1]; Form.C[Sel + 1] = t; Sel++; Changed(); } break;
    case ID_DELETE:
    del:
        if (!sc) break;
        memmove(&Form.C[Sel], &Form.C[Sel + 1], sizeof(FCTL) * (Form.Count - Sel - 1));
        Form.Count--;
        if (Sel >= (int)Form.Count) Sel = (int)Form.Count - 1;
        Changed();
        break;
    case ID_THEME: {
        static PCSTR names[16];
        for (ULONG i = 0; i < FormThemeCount; i++) names[i] = FormThemes[i].Name;
        OfcMenu(&Win, r.left, r.bottom, names, FormThemeCount, M_THEME, Form.Theme);
        break;
    }
    case ID_TITLE: Ask(ID_TITLE, "Form Title", "The form's title:", Form.Title); break;
    case ID_DESC: Ask(ID_DESC, "Description", "The line under the title:", Form.Description); break;
    case ID_FIELDNAME: if (sc && FormHasData(sc->Kind)) Ask(ID_FIELDNAME, "Field Name", "Field name (letters, numbers and _):", sc->Name); break;
    case ID_CTLLABEL: if (sc) Ask(ID_CTLLABEL, "Label", sc->Kind == FK_HEADING ? "The heading:" : sc->Kind == FK_LABEL ? "The text:" : "The words beside the control:", sc->Label); break;
    case ID_REQUIRED: if (sc && FormHasData(sc->Kind)) { sc->Required = !sc->Required; Changed(); } break;
    case ID_DEFAULT: if (sc && FormHasData(sc->Kind)) Ask(ID_DEFAULT, "Default Value", sc->Kind == FK_DATE ? "The date to start with (or Today):" : sc->Kind == FK_CHECK ? "Checked to start with? (true or false):" : "What's in it to start with:", sc->Default); break;
    case ID_CHOICES:
        if (sc && (sc->Kind == FK_OPTION || sc->Kind == FK_DROPDOWN || sc->Kind == FK_TABLE))
            Ask(ID_CHOICES, sc->Kind == FK_TABLE ? "Columns" : "Edit Choices", sc->Kind == FK_TABLE ? "The columns, separated by semicolons:" : "The choices, separated by semicolons:", sc->Choices);
        break;
    case ID_CHANGE: if (sc && FormHasData(sc->Kind)) { static PCSTR const m[] = { "Text Box", "Multi-line Text Box", "Number Box", "Date Picker", "Check Box", "Option Button", "Drop-Down List" }; OfcMenu(&Win, r.left, r.bottom, m, 7, M_CHANGE, sc->Kind - FK_TEXT); } break;
    case ID_PREVIEW: {
        /* a copy for Filler to open */
        WCHAR app[260], p[300], exe[300];
        if (ShGetUserFolder(L"AppData", app, ARRAYSIZE(app), TRUE)) { ShJoinPath(app, ARRAYSIZE(app), app, L"Apex Office"); OfcMakeFolder(app); }
        else wcscpy(app, L"C:\\");
        ShJoinPath(p, ARRAYSIZE(p), app, L"Preview.aform");
        if (!FormSave(&Form, p)) { ShErrorBox(&Win, "Apex Forms Designer", "The preview couldn't be made: there's no disk to put it on."); break; }
        ShJoinPath(exe, ARRAYSIZE(exe), ExeFolder, L"FILLER.EXE");
        if (!NT_SUCCESS(ShRunProgramFile(exe, p, FALSE))) ShErrorBox(&Win, "Apex Forms Designer", "Apex Forms Filler couldn't be started.");
        break;
    }
    case ID_PUBLISH: {
        WCHAR p[300];
        PublishPath(p, ARRAYSIZE(p));
        if (FormSave(&Form, p)) { CHAR m[300], u[260]; ShUtf16ToUtf8(u, sizeof(u), p, (ULONG)wcslen(p)); _snprintf(m, sizeof(m), "Published to %s. Open Apex Forms Filler to fill it in: it's on the New page.", u); _snprintf(Status, sizeof(Status), "%s", m); ShFilesChanged(); }
        else ShErrorBox(&Win, "Apex Forms Designer", "The form couldn't be published: Documents can't be written to.");
        break;
    }
    }
    ShInvalidateWindow(&Win);
}
static VOID GetState(int Id, OFC_STATE *s)
{
    FCTL *c = SelCtl();
    switch (Id) {
    case ID_CTX_PROPS: s->Checked = c != NULL; break;
    case ID_UP: s->Disabled = Sel <= 0; break;
    case ID_DOWN: s->Disabled = !c || (ULONG)Sel + 1 >= Form.Count; break;
    case ID_DELETE: case ID_CUT: case ID_COPY: case ID_CTLLABEL: s->Disabled = !c; break;
    case ID_PASTE: s->Disabled = !HaveClip; break;
    case ID_FIELDNAME: case ID_DEFAULT: case ID_CHANGE: s->Disabled = !c || !FormHasData(c->Kind) || (Id == ID_CHANGE && c->Kind == FK_TABLE); break;
    case ID_REQUIRED: s->Disabled = !c || !FormHasData(c->Kind); s->Checked = c && c->Required; break;
    case ID_CHOICES: s->Disabled = !c || !(c->Kind == FK_OPTION || c->Kind == FK_DROPDOWN || c->Kind == FK_TABLE); break;
    }
}
static CHAR InfoBuf[400];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet";
    if (Doc.Path[0]) ShUtf16ToUtf8(where, sizeof(where), Doc.Path, (ULONG)wcslen(Doc.Path));
    ULONG fields = 0;
    for (ULONG i = 0; i < Form.Count; i++) if (FormHasData(Form.C[i].Kind)) fields++;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Form\t%s\nLocation\t%s\nControls\t%lu\nFields\t%lu\nTheme\t%s\nPublish\tQuick Publish puts it in Documents\\Apex Forms", Form.Title, where, Form.Count, fields, FormThemes[Form.Theme].Name);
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
    RECT pane = Pane();
    if (PtInRect(&pane, x, y)) {
        LONG yy = pane.top + 82;
        for (ULONG i = 0; i < Form.Count; i++) {
            FCTL *ct = &Form.C[i];
            if (!FormHasData(ct->Kind)) continue;
            if (y >= yy && y < yy + 22) return EL_FIELD + (int)i;
            yy += 23;
            if (ct->Kind == FK_TABLE) yy += 20 * (LONG)ChoiceCount(ct->Choices);
        }
        return 0;
    }
    RECT cv = Canvas();
    if (!PtInRect(&cv, x, y)) return 0;
    FormLayout(&Form, &Values, PaperX(), PaperY(), PaperW());
    for (ULONG i = 0; i < Form.Count; i++) { RECT r = InflateRectR(Form.C[i].R, 4); if (PtInRect(&r, x, y)) return EL_CTL + (int)i; }
    return EL_PAPER;
}
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    Status[0] = 0;
    if (id >= EL_CTL && id < EL_CTL + MAX_CTLS) {
        Sel = id - EL_CTL;
        if (Dbl) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_CTLLABEL, -1 }; Execute(&cmd); }
        else OfcShowTab(&Bar, w, "Properties");
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_FIELD && id < EL_FIELD + MAX_CTLS) {
        Sel = id - EL_FIELD;
        /* scroll the control into view */
        FormLayout(&Form, &Values, PaperX(), PaperY(), PaperW());
        RECT cv = Canvas();
        if (Form.C[Sel].R.top < cv.top || Form.C[Sel].R.bottom > cv.bottom) ScrollY = MAX(0, ScrollY + Form.C[Sel].R.top - cv.top - 60);
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_PAPER) { Sel = -1; ShInvalidateWindow(w); return; }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
}
static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_THEME && Cmd < M_THEME + (int)FormThemeCount) { Form.Theme = Cmd - M_THEME; Changed(); }
    else if (Cmd >= M_CHANGE && Cmd < M_CHANGE + 7 && SelCtl()) {
        FCTL *c = SelCtl();
        UCHAR k = (UCHAR)(FK_TEXT + Cmd - M_CHANGE);
        if ((k == FK_OPTION || k == FK_DROPDOWN) && !c->Choices[0]) strcpy(c->Choices, "Choice 1;Choice 2;Choice 3");
        c->Kind = k;
        Changed();
    }
    ShInvalidateWindow(w);
}
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (k->Code == 0x3F) c.Id = ID_PREVIEW;                       /* F5 */
    else if (k->Ctrl && k->Code == 0x1F) { OfcDocSave(&Doc); return; }
    else if (k->Ctrl && k->Code == 0x18) { OfcDocOpen(&Doc, NULL); return; }
    else if (k->Ctrl && k->Code == 0x31) { OfcDocNew(&Doc, 0); return; }
    else if (k->Ctrl && k->Code == 0x48) c.Id = ID_UP;
    else if (k->Ctrl && k->Code == 0x50) c.Id = ID_DOWN;
    else if (k->Ctrl && k->Code == 0x2E) c.Id = ID_COPY;
    else if (k->Ctrl && k->Code == 0x2D) c.Id = ID_CUT;
    else if (k->Ctrl && k->Code == 0x2F) c.Id = ID_PASTE;
    else if (k->Code == 0x53) c.Id = ID_DELETE;
    else if (k->Code == 0x48) { if (Sel > 0) Sel--; ShInvalidateWindow(w); return; }
    else if (k->Code == 0x50) { if (Sel + 1 < (int)Form.Count) Sel++; ShInvalidateWindow(w); return; }
    else if (k->Ch == '\n' && SelCtl()) c.Id = ID_CTLLABEL;
    else if (k->Code == 0x01) { Sel = -1; ShInvalidateWindow(w); return; }
    if (c.Id) Execute(&c);
}
static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    RECT cv = Canvas();
    FormLayout(&Form, &Values, PaperX(), PaperY(), PaperW());
    ScrollY = CLAMP(ScrollY - Delta * 60, 0, MAX(0, FormHeight(&Form) + 40 - (cv.bottom - cv.top)));
    ShInvalidateWindow(w);
}
static VOID Tick(PSHWINDOW w) { OfcTick(&Bar, w); }
static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); return OfcDocQueryClose(&Doc); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        wcsncpy(ExeFolder, Args->Folder, 259);
        Doc = (OFC_DOC){ &Win, &Bar, L".aform", "Apex Forms templates (.aform)", "Template", NewForm, Load, Save };
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"FORMS16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1040, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 700;
        Win.MinH = 420;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
    }
    if (Args->Document) OfcDocOpen(&Doc, Args->Document);
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
