/*
 * notebook.c - Apex Notebook, Apex Office's digital notebook (like OneNote 2010).
 *
 * Notebooks hold sections, sections hold pages, and a page holds notes you put anywhere: click
 * on the page and type. There's nothing to save: every change is kept as you go. A notebook is
 * a folder in Documents\Apex Notebooks (or anywhere, opened from Backstage), and each section
 * is a .anb file in it, so notebooks can be copied, backed up and shared like any folder.
 * Notes can be to-do lists with check boxes, bulleted lists or pictures; the search box finds
 * pages in every notebook.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank notebook", "Personal notebook", "School notebook", "Work notebook" };
static const OFC_APP App = { "Apex Notebook", RGB(128, 57, 123), RGB(96, 38, 92), OBS_OPEN | OBS_CLOSE | OBS_INFO | OBS_RECENT | OBS_NEW | OBS_HELP | OBS_EXIT,
                             Templates, ARRAYSIZE(Templates), G_NOTEAPP, "Notes, lists and ideas, all in one place" };

#define MAX_NB    12
#define MAX_SEC   30
#define MAX_PAGES 80
#define MAX_NOTES 60
#define NAV_W     184
#define TABS_H    30
#define LIST_W    186
#define SEARCH_H  30

typedef struct _NOTE {
    LONG X, Y, W;                       /* from the page's top left, at 100% */
    UCHAR Family, Size;
    BOOLEAN Bold, Italic;
    ULONG Color;
    OFC_TEXT T;
    OFC_PICTURE Pic;
    LONG PicW, PicH;
} NOTE;
typedef struct _NPAGE {
    OFC_TEXT Title;
    LONG Day, Minute;                   /* when it was made */
    NOTE *Notes[MAX_NOTES];
    ULONG Count;
} NPAGE;
typedef struct _SECTION {
    WCHAR File[260];
    CHAR Name[64];
    ULONG Color;
    NPAGE *Pages[MAX_PAGES];
    ULONG Count;
    BOOLEAN Dirty;
} SECTION;
typedef struct _NOTEBOOK {
    WCHAR Folder[260];
    CHAR Name[64];
    SECTION *Sec[MAX_SEC];
    ULONG Count;
    BOOLEAN Expanded;
    ULONG Color;
} NOTEBOOK;

static NOTEBOOK *Books[MAX_NB];
static ULONG BookCount, CurBook, CurSec, CurPage;
static int Active = -1;                 /* -1 nothing, -2 the title, -3 the search box, 0+ a note */
static int HotNote = -1;
static BOOLEAN RuleLines, CaretOn = TRUE;
static ULONG PageColor = RGB(255, 255, 255);
static ULONGLONG CaretAt, ChangedAt;
static LONG ScrollY, ListScroll;
static OFC_TEXT Search;
static struct { UCHAR B, S, P; } Results[200];
static ULONG ResultCount;
static CHAR Status[160];
static OFC_BAR Bar;
static LONG DragX, DragY, OrigX, OrigY, OrigW;
static int DragKind;                    /* 0 none, 1 move a note, 2 its width, 3 select text */
static int MenuTarget;                  /* the notebook or section a right-click was on */

static const ULONG SecColors[] = {
    RGB(145, 186, 174), RGB(246, 182, 120), RGB(186, 206, 125), RGB(155, 187, 225), RGB(213, 164, 187), RGB(240, 216, 120),
    RGB(184, 168, 221), RGB(142, 202, 202), RGB(239, 151, 151), RGB(178, 190, 140),
};

enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_FONT, ID_SIZE, ID_GROW, ID_SHRINK, ID_BOLD, ID_ITALIC, ID_COLOR, ID_BULLETS,
    ID_TODO, ID_STAR, ID_CLEARTAG, ID_NEWPAGE, ID_NEWSECTION, ID_NEWNOTEBOOK, ID_PICTURE, ID_DATE, ID_TIME, ID_DATETIME,
    ID_RULES, ID_PAGECOLOR, ID_COPYPAGE, ID_MAILPAGE, ID_FIND, ID_DELPAGE, ID_DELNOTE, ID_UNDOX, ID_FONTDLG,
};
enum { M_NB = 2000, M_SEC = 2100, M_PAGE = 2200 };
enum { EL_TAB = 3000, EL_ADDSEC = 3099, EL_ROW = 3100, EL_NEWPAGE = 3299, EL_SEARCH = 3300, EL_CANVAS = 3400, EL_TITLE = 3401,
       EL_NOTE = 3500, EL_GRIP = 3600, EL_EDGE = 3700, EL_NAV = 4000 };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)" },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM TextItems[] = {
    { ID_FONT, OB_DROP, 0, 0, "Apex Body", 124, "Font\nThe font of the note you're typing in." },
    { ID_SIZE, OB_DROP, 0, 0, "11", 44, "Font Size" },
    { ID_GROW, OB_BUTTON, G_GROW, OF_NOLABEL, NULL, 0, "Grow Font" },
    { ID_SHRINK, OB_BUTTON, G_SHRINK, OF_NOLABEL, NULL, 0, "Shrink Font" },
    { ID_BOLD, OB_TOGGLE, G_BOLD, OF_NOLABEL | OF_ROW, NULL, 0, "Bold (Ctrl+B)" },
    { ID_ITALIC, OB_TOGGLE, G_ITALIC, OF_NOLABEL, NULL, 0, "Italic (Ctrl+I)" },
    { ID_COLOR, OB_COLOR, G_TEXTCOLOR, OF_NOLABEL, NULL, 0, "Font Color" },
    { ID_BULLETS, OB_BUTTON, G_BULLETS, OF_NOLABEL, NULL, 0, "Bullets\nStart a bulleted list." },
};
static const OFC_ITEM TagItems[] = {
    { ID_TODO, OB_BUTTON, G_TODO, 0, "To Do", 0, "To Do (Ctrl+1)\nPut a check box in front of the line; click it when it's done." },
    { ID_STAR, OB_BUTTON, G_STAR, OF_ROW, "Important", 0, "Important (Ctrl+2)\nPut a star on the line." },
    { ID_CLEARTAG, OB_BUTTON, G_CLEARFMT, OF_ROW, "Remove Tag", 0, "Remove Tag (Ctrl+0)" },
};
static const OFC_ITEM FindItems[] = {
    { ID_FIND, OB_BUTTON, G_FIND, OF_LARGE, "Find\nPages", 0, "Search All Notebooks (Ctrl+E)\nFind every page with the words you type." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Basic Text", TextItems, ID_FONTDLG), OFC_GROUP_OF("Tags", TagItems, 0),
    OFC_GROUP_OF("Find", FindItems, 0),
};
static const OFC_ITEM InsItems[] = {
    { ID_NEWPAGE, OB_BUTTON, G_PAGE, OF_LARGE, "New\nPage", 0, "New Page (Ctrl+N)\nAdd a page to this section." },
    { ID_NEWSECTION, OB_BUTTON, G_SECTION, OF_LARGE, "New\nSection", 0, "New Section (Ctrl+T)\nAdd a section to this notebook." },
};
static const OFC_ITEM ImgItems[] = {
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture\nPut a picture from a file on the page." },
};
static const OFC_ITEM StampItems[] = {
    { ID_DATE, OB_BUTTON, G_DATE, 0, "Date", 0, "Date (Alt+Shift+D)" },
    { ID_TIME, OB_BUTTON, G_RECENT, OF_ROW, "Time", 0, "Time (Alt+Shift+T)" },
    { ID_DATETIME, OB_BUTTON, G_DATETIME, OF_ROW, "Date & Time", 0, "Date & Time (Alt+Shift+F)" },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Pages", InsItems, 0), OFC_GROUP_OF("Images", ImgItems, 0), OFC_GROUP_OF("Time Stamp", StampItems, 0) };
static const OFC_ITEM ShareItems[] = {
    { ID_MAILPAGE, OB_BUTTON, G_MAIL, OF_LARGE, "E-mail\nPage", 0, "E-mail Page\nStart a message in Apex Mail with this page in it." },
    { ID_COPYPAGE, OB_BUTTON, G_COPY, OF_LARGE, "Copy Page\nas Text", 0, "Copy Page as Text\nPut the whole page on the Clipboard." },
};
static const OFC_ITEM ShareNbItems[] = {
    { ID_NEWNOTEBOOK, OB_BUTTON, G_NOTEBOOK, OF_LARGE, "New\nNotebook", 0, "New Notebook\nStart another notebook." },
};
static const OFC_GROUP ShareGroups[] = { OFC_GROUP_OF("E-mail", ShareItems, 0), OFC_GROUP_OF("Notebook", ShareNbItems, 0) };
static const OFC_ITEM PageSetItems[] = {
    { ID_PAGECOLOR, OB_COLOR, G_FILL, OF_LARGE, "Page\nColor", 0, "Page Color\nThe background of the pages." },
    { ID_RULES, OB_CHECK, 0, 0, "Rule Lines", 0, "Rule Lines\nShow lines on the pages, like notebook paper." },
};
static const OFC_ITEM DelItems[] = {
    { ID_DELPAGE, OB_BUTTON, G_DELETE, OF_LARGE, "Delete\nPage", 0, "Delete Page\nThrow this page away." },
    { ID_DELNOTE, OB_BUTTON, G_ROWDEL, OF_LARGE, "Delete\nNote", 0, "Delete Note\nThrow away the note you're in." },
};
static const OFC_GROUP ViewGroups[] = { OFC_GROUP_OF("Page Setup", PageSetItems, 0), OFC_GROUP_OF("Organize", DelItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups), OFC_TAB_OF("Share", ShareGroups), OFC_TAB_OF("View", ViewGroups),
};
static const OFC_ITEM Qat[] = {
    { ID_NEWPAGE, OB_BUTTON, G_PAGE, 0, "New Page", 0, "New Page (Ctrl+N)" },
    { ID_DATETIME, OB_BUTTON, G_DATETIME, 0, "Date & Time", 0, "Insert Date & Time" },
};

/* text at a top edge rather than a baseline */
static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtCentered(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c)
{
    LONG w = FontMeasure(f, t);
    FontDraw(s, f, r.left + MAX(0, (r.right - r.left - w) / 2), r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
}
static WCHAR ExeFolder[260];

/* ------------------------------------------------------------ the model */
static NOTEBOOK *Book(VOID) { return CurBook < BookCount ? Books[CurBook] : NULL; }
static SECTION *Sec(VOID) { NOTEBOOK *b = Book(); return b && CurSec < b->Count ? b->Sec[CurSec] : NULL; }
static NPAGE *Page(VOID) { SECTION *s = Sec(); return s && CurPage < s->Count ? s->Pages[CurPage] : NULL; }
static NOTE *ActiveNote(VOID) { NPAGE *p = Page(); return p && Active >= 0 && Active < (int)p->Count ? p->Notes[Active] : NULL; }

static VOID FreeNote(NOTE *n) { if (!n) return; OfcTextFree(&n->T); OfcPicFree(&n->Pic); ExFreePool(n); }
static VOID FreePage(NPAGE *p) { if (!p) return; for (ULONG i = 0; i < p->Count; i++) FreeNote(p->Notes[i]); OfcTextFree(&p->Title); ExFreePool(p); }
static VOID FreeSec(SECTION *s) { if (!s) return; for (ULONG i = 0; i < s->Count; i++) FreePage(s->Pages[i]); ExFreePool(s); }
static VOID FreeBook(NOTEBOOK *b) { if (!b) return; for (ULONG i = 0; i < b->Count; i++) FreeSec(b->Sec[i]); ExFreePool(b); }

static NOTE *NewNote(LONG X, LONG Y, LONG W)
{
    NOTE *n = OfcAlloc(sizeof(NOTE));
    if (!n) return NULL;
    n->X = X; n->Y = Y; n->W = W;
    n->Family = DF_BODY; n->Size = 11;
    OfcTextInit(&n->T, NULL);
    return n;
}
static NOTE *AddNote(NPAGE *p, NOTE *n) { if (!n || !p || p->Count >= MAX_NOTES) { FreeNote(n); return NULL; } p->Notes[p->Count++] = n; return n; }
static NOTE *Note(NPAGE *p, LONG X, LONG Y, LONG W, PCSTR Text)
{
    NOTE *n = AddNote(p, NewNote(X, Y, W));
    if (n) OfcTextSet(&n->T, Text, (ULONG)strlen(Text));
    return n;
}
static NPAGE *NewPageObj(PCSTR Title)
{
    NPAGE *p = OfcAlloc(sizeof(NPAGE));
    if (!p) return NULL;
    OfcTextInit(&p->Title, NULL);
    p->Title.SingleLine = TRUE;
    if (Title) OfcTextSet(&p->Title, Title, (ULONG)strlen(Title));
    p->Day = OfcToday();
    p->Minute = OfcNowMinutes();
    return p;
}
static NPAGE *AddPage(SECTION *s, PCSTR Title) { NPAGE *p = s && s->Count < MAX_PAGES ? NewPageObj(Title) : NULL; if (p) s->Pages[s->Count++] = p; return p; }

/* ------------------------------------------------------------ files: a section is APEXNOTEBOOK 1 */
static BOOLEAN SaveSection(SECTION *s)
{
    OFC_BUF b = { 0 };
    OfcPrintf(&b, "APEXNOTEBOOK 1\r\ncolor %x\r\n", s->Color & 0xFFFFFF);
    for (ULONG i = 0; i < s->Count; i++) {
        NPAGE *p = s->Pages[i];
        OfcPrintf(&b, "page %ld %ld\t", p->Day, p->Minute);
        OfcPutEscaped(&b, p->Title.Text, p->Title.Len);
        OfcPuts(&b, "\r\n");
        for (ULONG k = 0; k < p->Count; k++) {
            NOTE *n = p->Notes[k];
            if (!n->T.Len && !n->Pic.Data) continue;
            OfcPrintf(&b, "note %ld %ld %ld %u %u %u %u %x %ld %ld\t", n->X, n->Y, n->W, n->Family, n->Size, n->Bold, n->Italic, n->Color & 0xFFFFFF, n->PicW, n->PicH);
            OfcPutEscaped(&b, n->T.Text, n->T.Len);
            OfcPuts(&b, "\t");
            if (n->Pic.Data) OfcBase64(&b, n->Pic.Data, n->Pic.Len);
            OfcPuts(&b, "\r\n");
        }
    }
    NTSTATUS st = b.Failed ? STATUS_INSUFFICIENT_RESOURCES : IoWriteWholeFile(s->File, b.Data, b.Len);
    OfcBufFree(&b);
    s->Dirty = FALSE;                   /* failed or not: no trying again every second */
    if (!NT_SUCCESS(st)) _snprintf(Status, sizeof(Status), "Apex Notebook couldn't keep the changes to %s (0x%08lX): there's no disk to keep them on.", s->Name, st);
    return NT_SUCCESS(st);
}
static VOID SaveAll(VOID)
{
    for (ULONG i = 0; i < BookCount; i++) for (ULONG k = 0; k < Books[i]->Count; k++) if (Books[i]->Sec[k]->Dirty) SaveSection(Books[i]->Sec[k]);
}

static LONG Num(PCHAR *p) { LONG v = 0; BOOLEAN n = FALSE; while (**p == ' ') (*p)++; if (**p == '-') { n = TRUE; (*p)++; } while (isdigit_(**p)) v = v * 10 + (*(*p)++ - '0'); return n ? -v : v; }
static ULONG HexN(PCHAR *p) { ULONG v = 0; while (**p == ' ') (*p)++; for (;; (*p)++) { CHAR c = (CHAR)tolower_(**p); if (isdigit_(c)) v = v * 16 + (ULONG)(c - '0'); else if (c >= 'a' && c <= 'f') v = v * 16 + (ULONG)(c - 'a' + 10); else break; } return v; }

static SECTION *LoadSection(PCWSTR File, ULONG Index)
{
    SECTION *s = OfcAlloc(sizeof(SECTION));
    if (!s) return NULL;
    wcsncpy(s->File, File, 259);
    OfcLeafUtf8(File, s->Name, sizeof(s->Name));
    PCHAR dot = strrchr(s->Name, '.');
    if (dot) *dot = 0;
    s->Color = SecColors[Index % ARRAYSIZE(SecColors)];
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) return s;
    PCHAR line = OfcNextLine(&L);
    if (!line || strncmp(line, "APEXNOTEBOOK", 12)) { OfcLinesClose(&L); return s; }
    NPAGE *p = NULL;
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR q = line;
        if (!strncmp(q, "color ", 6)) { q += 6; s->Color = HexN(&q) | 0xFF000000u; }
        else if (!strncmp(q, "page ", 5)) {
            q += 5;
            LONG day = Num(&q), min = Num(&q);
            PCHAR rest = strchr(q, '\t');
            p = AddPage(s, NULL);
            if (!p) continue;
            p->Day = day; p->Minute = min;
            if (rest) { rest++; PCHAR t = OfcField(&rest); OfcTextSet(&p->Title, t, (ULONG)strlen(t)); }
        } else if (!strncmp(q, "note ", 5) && p) {
            q += 5;
            LONG x = Num(&q), y = Num(&q), w = Num(&q);
            NOTE *n = AddNote(p, NewNote(x, y, MAX(w, 40)));
            if (!n) continue;
            n->Family = (UCHAR)MIN(Num(&q), DF_COUNT - 1); n->Size = (UCHAR)CLAMP(Num(&q), 6, 96);
            n->Bold = Num(&q) != 0; n->Italic = Num(&q) != 0; n->Color = HexN(&q);
            n->PicW = Num(&q); n->PicH = Num(&q);
            PCHAR rest = strchr(q, '\t');
            if (!rest) continue;
            rest++;
            PCHAR t = OfcField(&rest);
            OfcTextSet(&n->T, t, (ULONG)strlen(t));
            if (rest && *rest) {
                ULONG max = (ULONG)strlen(rest) * 3 / 4 + 4;
                PUCHAR d = ExAllocatePoolWithTag(NonPagedPool, max, 'bnPA');
                if (d) { ULONG len = OfcUnbase64(rest, d, max); OfcPicSet(&n->Pic, d, len); ExFreePool(d); }
            }
        }
    }
    OfcLinesClose(&L);
    return s;
}

typedef struct { WCHAR Names[MAX_SEC][64]; ULONG Count; BOOLEAN Folders; } NAMES;
static VOID CollectFile(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    NAMES *n = Ctx;
    if (n->Count >= MAX_SEC || wcslen(Name) >= 64) return;
    if (n->Folders ? !Folder : (Folder || !OfcHasExt(Name, L".anb"))) return;
    wcscpy(n->Names[n->Count++], Name);
}
static VOID SortNames(NAMES *n)
{
    for (ULONG i = 1; i < n->Count; i++)
        for (ULONG k = i; k > 0 && _wcsicmp(n->Names[k - 1], n->Names[k]) > 0; k--) {
            WCHAR t[64];
            wcscpy(t, n->Names[k]); wcscpy(n->Names[k], n->Names[k - 1]); wcscpy(n->Names[k - 1], t);
        }
}

static NOTEBOOK *LoadBook(PCWSTR Folder)
{
    for (ULONG i = 0; i < BookCount; i++) if (!_wcsicmp(Books[i]->Folder, Folder)) return Books[i];
    if (BookCount >= MAX_NB) return NULL;
    NOTEBOOK *b = OfcAlloc(sizeof(NOTEBOOK));
    NAMES *n = OfcAlloc(sizeof(NAMES));
    if (!b || !n) { if (b) ExFreePool(b); if (n) ExFreePool(n); return NULL; }
    wcsncpy(b->Folder, Folder, 259);
    OfcLeafUtf8(Folder, b->Name, sizeof(b->Name));
    b->Color = SecColors[(BookCount * 3 + 1) % ARRAYSIZE(SecColors)];
    OfcListFolder(Folder, CollectFile, n);
    SortNames(n);
    for (ULONG i = 0; i < n->Count; i++) {
        WCHAR f[260];
        ShJoinPath(f, ARRAYSIZE(f), Folder, n->Names[i]);
        SECTION *s = LoadSection(f, i);
        if (s) b->Sec[b->Count++] = s;
    }
    ExFreePool(n);
    Books[BookCount++] = b;
    return b;
}

static SECTION *NewSection(NOTEBOOK *b, PCSTR Name)
{
    if (!b || b->Count >= MAX_SEC) return NULL;
    SECTION *s = OfcAlloc(sizeof(SECTION));
    if (!s) return NULL;
    /* a name that isn't taken: "New Section 1", "New Section 2" */
    CHAR nm[64];
    for (int k = 0; k < 99; k++) {
        if (k) _snprintf(nm, sizeof(nm), "%s %d", Name, k + 1); else _snprintf(nm, sizeof(nm), "%s", Name);
        BOOLEAN taken = FALSE;
        for (ULONG i = 0; i < b->Count; i++) if (!OfcStrICmp(b->Sec[i]->Name, nm)) taken = TRUE;
        if (!taken) break;
    }
    strcpy(s->Name, nm);
    WCHAR w[80];
    OfcToWide(w, 70, nm, (ULONG)strlen(nm));
    wcscat(w, L".anb");
    ShJoinPath(s->File, ARRAYSIZE(s->File), b->Folder, w);
    s->Color = SecColors[b->Count % ARRAYSIZE(SecColors)] | 0xFF000000u;
    b->Sec[b->Count++] = s;
    s->Dirty = TRUE;
    return s;
}

static VOID FillTemplate(NOTEBOOK *b, LONG T)
{
    SECTION *s;
    NPAGE *p;
    NOTE *n;
    switch (T) {
    case 1:                                             /* personal, like the notebook OneNote starts with */
        s = NewSection(b, "General");
        p = AddPage(s, "Welcome to Apex Notebook");
        Note(p, 0, 90, 520, "Apex Notebook is a place for all your notes: ideas, lists, plans, pictures, and anything else you want to keep.");
        n = Note(p, 0, 150, 300, "Getting started");
        if (n) { n->Bold = TRUE; n->Size = 14; n->Color = RGB(31, 73, 125); }
        Note(p, 0, 192, 520, "\x03""Click anywhere on a page and type: that's a note. Drag the bar on top of it to move it.\n"
                              "\x03""Every change is kept as you go. There's no Save button to remember.\n"
                              "\x03""Pages are on the right, sections are the tabs across the top, and notebooks are on the left.\n"
                              "\x03""Type in the search box to find any page in any notebook.");
        Note(p, 0, 340, 300, "\x01Try a to-do list\n\x02Open Apex Notebook\n\x01Make a page of your own");
        s = NewSection(b, "Quick Notes");
        AddPage(s, "Shopping list");
        Note(s->Pages[0], 0, 90, 300, "\x01Milk\n\x01Bread\n\x01Apples\n\x01Coffee");
        break;
    case 2:                                             /* school */
        NewSection(b, "Class Notes"); NewSection(b, "Homework"); NewSection(b, "Research");
        p = AddPage(b->Sec[1], "This week");
        Note(p, 0, 90, 400, "\x01Read chapter 4\n\x01Math problems 1 to 20\n\x01Science project outline");
        AddPage(b->Sec[0], "Lecture 1");
        break;
    case 3:                                             /* work */
        NewSection(b, "Meetings"); NewSection(b, "Projects"); NewSection(b, "To Do");
        p = AddPage(b->Sec[0], "Team meeting");
        Note(p, 0, 90, 300, "Attendees");
        n = Note(p, 0, 130, 480, "Agenda\n\x03Status updates\n\x03Plans for next week\n\x03Questions");
        Note(p, 0, 240, 480, "Action items\n\x01");
        AddPage(b->Sec[2], "This week");
        break;
    default:
        NewSection(b, "New Section");
        break;
    }
    for (ULONG i = 0; i < b->Count; i++) { if (!b->Sec[i]->Count) AddPage(b->Sec[i], NULL); b->Sec[i]->Dirty = TRUE; }
}

static VOID GoTo(ULONG B, ULONG S, ULONG P);
static VOID MakeNotebook(PCSTR Name, LONG Template)
{
    WCHAR root[260], f[260], w[80];
    if (!OfcDataFolder(L"Apex Notebooks", root, ARRAYSIZE(root))) wcscpy(root, L"C:\\Apex Notebooks");   /* no disk: the notebook lives until Apex Notebook closes */
    OfcToWide(w, 70, Name, (ULONG)strlen(Name));
    for (PWCHAR c = w; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_';
    ShJoinPath(f, ARRAYSIZE(f), root, w);
    for (ULONG i = 0; i < BookCount; i++) if (!_wcsicmp(Books[i]->Folder, f)) { ShErrorBox(&Win, "Apex Notebook", "There's already a notebook with that name."); return; }
    OfcMakeFolder(f);
    NOTEBOOK *b = LoadBook(f);
    if (!b) return;
    if (!b->Count) FillTemplate(b, Template);
    b->Expanded = TRUE;
    SaveAll();
    OfcAddRecent(&Bar, f);
    GoTo(BookCount - 1, 0, 0);
}

static VOID LoadAllBooks(VOID)
{
    WCHAR root[260];
    NAMES *n = OfcAlloc(sizeof(NAMES));
    if (!n) return;
    if (!OfcDataFolder(L"Apex Notebooks", root, ARRAYSIZE(root))) { ExFreePool(n); MakeNotebook("My Notebook", 1); if (BookCount) Books[0]->Expanded = TRUE; return; }
    n->Folders = TRUE;
    OfcListFolder(root, CollectFile, n);
    SortNames(n);
    for (ULONG i = 0; i < n->Count; i++) { WCHAR f[260]; ShJoinPath(f, ARRAYSIZE(f), root, n->Names[i]); LoadBook(f); }
    ExFreePool(n);
    if (!BookCount) MakeNotebook("My Notebook", 1);
    if (BookCount) Books[0]->Expanded = TRUE;
}

/* ------------------------------------------------------------ geometry */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static RECT NavRect(VOID) { RECT c = Content(); return (RECT){ c.left, c.top, c.left + NAV_W, c.bottom }; }
static RECT TabsRect(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W, c.top, c.right, c.top + TABS_H }; }
static RECT ListRect(VOID) { RECT c = Content(); return (RECT){ c.right - LIST_W, c.top + TABS_H, c.right, c.bottom }; }
static RECT CanvasRect(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W + 4, c.top + TABS_H + 4, c.right - LIST_W, c.bottom - 4 }; }
static LONG OriginX(VOID) { return CanvasRect().left + 44; }
static LONG OriginY(VOID) { return CanvasRect().top + 26 - ScrollY; }
static RECT TitleRect(VOID) { LONG x = OriginX(), y = OriginY(); return (RECT){ x, y, x + MIN(520, CanvasRect().right - x - 20), y + 34 }; }
static RECT SearchRect(VOID) { RECT l = ListRect(); return (RECT){ l.left + 6, l.top + 4, l.right - 6, l.top + SEARCH_H - 4 }; }
static RECT RowRect(ULONG i) { RECT l = ListRect(); LONG h = Search.Len ? 36 : 26; return MakeRect(l.left, l.top + SEARCH_H + 30 + (LONG)i * h - ListScroll, l.right - l.left, h); }
static RECT NewPageRect(VOID) { RECT l = ListRect(); return MakeRect(l.left + 6, l.top + SEARCH_H + 2, l.right - l.left - 12, 24); }

static VOID SetNoteFont(NOTE *n)
{
    PAPXFONT f = OfcFont(n->Family, n->Size, n->Bold, n->Italic);
    if (n->T.Font != f) { n->T.Font = f; n->T.Dirty = TRUE; }
    n->T.Color = n->Color ? n->Color | 0xFF000000u : RGB(0, 0, 0);
}
static RECT NoteText(NOTE *n)          /* where the note's text (or picture) is on screen */
{
    LONG x = OriginX() + n->X, y = OriginY() + n->Y;
    if (n->Pic.Data) return MakeRect(x, y, n->PicW, n->PicH);
    SetNoteFont(n);
    return MakeRect(x, y, n->W, MAX(OfcTextHeight(&n->T, n->W), 18));
}
static RECT NoteFrame(NOTE *n) { RECT t = NoteText(n); return (RECT){ t.left - 6, t.top - 12, t.right + 6, t.bottom + 5 }; }

static ULONG Light(ULONG c, int k) { ULONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255; return RGB(255 - (255 - r) * k / 100, 255 - (255 - g) * k / 100, 255 - (255 - b) * k / 100); }
static ULONG Dark(ULONG c, int k) { ULONG r = (c >> 16) & 255, g = (c >> 8) & 255, b = c & 255; return RGB(r * k / 100, g * k / 100, b * k / 100); }

/* the section tabs: the width of each */
static LONG TabW(SECTION *s) { return MIN(160, FontMeasure(Apxw.FontUi, s->Name) + 26); }

/* ------------------------------------------------------------ searching */
static VOID RunSearch(VOID)
{
    ResultCount = 0;
    CHAR q[128];
    ULONG n = MIN(Search.Len, (ULONG)sizeof(q) - 1);
    memcpy(q, Search.Text, n);
    q[n] = 0;
    if (!n) return;
    for (ULONG b = 0; b < BookCount; b++) for (ULONG s = 0; s < Books[b]->Count; s++) {
        SECTION *sec = Books[b]->Sec[s];
        for (ULONG p = 0; p < sec->Count && ResultCount < ARRAYSIZE(Results); p++) {
            NPAGE *pg = sec->Pages[p];
            BOOLEAN hit = FALSE;
            if (pg->Title.Len) { CHAR t[200]; ULONG l = MIN(pg->Title.Len, 199u); memcpy(t, pg->Title.Text, l); t[l] = 0; hit = OfcStrIStr(t, q) != NULL; }
            for (ULONG k = 0; k < pg->Count && !hit; k++) {
                NOTE *nt = pg->Notes[k];
                if (!nt->T.Len) continue;
                /* the text isn't zero-terminated: look through a copy */
                PCHAR c = OfcStrDupN(nt->T.Text, nt->T.Len);
                if (c) { hit = OfcStrIStr(c, q) != NULL; ExFreePool(c); }
            }
            if (hit) { Results[ResultCount].B = (UCHAR)b; Results[ResultCount].S = (UCHAR)s; Results[ResultCount].P = (UCHAR)p; ResultCount++; }
        }
    }
}
static BOOLEAN Searching(VOID) { return Search.Len > 0; }

/* ------------------------------------------------------------ painting */
static VOID PageTitle(NPAGE *p, PCHAR Out, ULONG Size)
{
    if (!p || !p->Title.Len) { _snprintf(Out, Size, "Untitled page"); return; }
    ULONG n = MIN(p->Title.Len, Size - 1);
    memcpy(Out, p->Title.Text, n);
    Out[n] = 0;
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x;
    SECTION *sec = Sec();
    ULONG sc = sec ? sec->Color & 0xFFFFFF : RGB(200, 200, 200);
    /* the Navigation bar: notebooks and their sections */
    RECT nav = NavRect();
    if (IntersectRect(&x, &clip, &nav)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, nav, RGB(239, 242, 247), RGB(225, 230, 238));
        GdiFillRect(s, MakeRect(nav.right - 1, nav.top, 1, nav.bottom - nav.top), RGB(182, 189, 199));
        Txt(s, Apxw.FontUiBold, nav.left + 10, nav.top + 8, "Notebooks:", RGB(60, 66, 76));
        LONG y = nav.top + 32;
        for (ULONG b = 0; b < BookCount; b++) {
            NOTEBOOK *bk = Books[b];
            RECT r = MakeRect(nav.left + 4, y, NAV_W - 9, 26);
            if (w->Hot == EL_NAV + (int)b * 64) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            for (int q = 0; q < 4; q++) {           /* the expand / collapse triangle */
                if (bk->Expanded) GdiFillRect(s, MakeRect(r.left + 3 + q, y + 11 + q, 8 - 2 * q, 1), RGB(90, 96, 108));
                else GdiFillRect(s, MakeRect(r.left + 5 + q, y + 9 + q, 1, 8 - 2 * q), RGB(90, 96, 108));
            }
            GdiFillRect(s, MakeRect(r.left + 16, y + 4, 14, 18), bk->Color | 0xFF000000u);
            GdiFillRect(s, MakeRect(r.left + 16, y + 4, 3, 18), Dark(bk->Color, 70));
            Txt(s, b == CurBook ? Apxw.FontUiBold : Apxw.FontUi, r.left + 36, y + 5, bk->Name, RGB(30, 36, 46));
            y += 28;
            if (!bk->Expanded) continue;
            for (ULONG k = 0; k < bk->Count; k++) {
                RECT sr = MakeRect(nav.left + 20, y, NAV_W - 25, 24);
                BOOLEAN cur = b == CurBook && k == CurSec;
                if (cur) GdiRoundRect(s, sr, 2, RGB(255, 226, 150), RGB(252, 200, 110));
                else if (w->Hot == EL_NAV + (int)b * 64 + 1 + (int)k) GdiRoundRect(s, sr, 2, RGB(255, 245, 204), RGB(255, 232, 166));
                GdiFillRect(s, MakeRect(sr.left + 8, y + 7, 10, 10), bk->Sec[k]->Color | 0xFF000000u);
                GdiRoundFrame(s, MakeRect(sr.left + 8, y + 7, 10, 10), 0, Dark(bk->Sec[k]->Color, 70));
                Txt(s, Apxw.FontUi, sr.left + 26, y + 4, bk->Sec[k]->Name, RGB(30, 36, 46));
                y += 25;
            }
            y += 4;
        }
        GdiSetClip(s, &clip);
    }
    /* the section tabs */
    RECT tr = TabsRect();
    if (IntersectRect(&x, &clip, &tr)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, tr, RGB(232, 236, 242));
        GdiFillRect(s, MakeRect(tr.left, tr.bottom - 1, tr.right - tr.left, 1), Dark(sc, 80));
        NOTEBOOK *bk = Book();
        LONG tx = tr.left + 8;
        for (ULONG k = 0; bk && k < bk->Count; k++) {
            LONG tw = TabW(bk->Sec[k]);
            BOOLEAN cur = k == CurSec;
            RECT t = MakeRect(tx, tr.top + (cur ? 3 : 6), tw, tr.bottom - tr.top - (cur ? 3 : 6) + (cur ? 1 : 0));
            ULONG col = bk->Sec[k]->Color & 0xFFFFFF;
            GdiGradientRect(s, t, cur ? Light(col, 70) : Light(col, 60), cur ? Light(col, 70) : col);
            GdiRoundFrame(s, t, 0, Dark(col, cur ? 70 : 85));
            if (cur) GdiFillRect(s, MakeRect(t.left + 1, t.bottom - 1, tw - 2, 1), Light(col, 70));
            if (w->Hot == EL_TAB + (int)k && !cur) GdiFillRect(s, MakeRect(t.left + 1, t.top + 1, tw - 2, 2), RGB(255, 210, 110));
            RECT lt = MakeRect(t.left + 4, t.top, tw - 8, t.bottom - t.top);
            GdiSetClip(s, &lt);
            IntersectRect(&lt, &lt, &x);
            GdiSetClip(s, &lt);
            TxtCentered(s, cur ? Apxw.FontUiBold : Apxw.FontUi, lt, bk->Sec[k]->Name, RGB(30, 36, 46));
            GdiSetClip(s, &x);
            tx += tw + 2;
        }
        /* the new-section tab */
        RECT nt = MakeRect(tx, tr.top + 6, 28, tr.bottom - tr.top - 6);
        GdiRoundRect(s, nt, 2, w->Hot == EL_ADDSEC ? RGB(255, 236, 180) : RGB(244, 246, 249), RGB(226, 230, 236));
        GdiRoundFrame(s, nt, 2, RGB(170, 176, 186));
        TxtCentered(s, Apxw.FontUiBold, nt, "+", RGB(80, 86, 96));
        GdiSetClip(s, &clip);
    }
    /* the page list, with the search box */
    RECT lr = ListRect();
    if (IntersectRect(&x, &clip, &lr)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, lr, Light(sc, 22));
        GdiFillRect(s, MakeRect(lr.left, lr.top, 1, lr.bottom - lr.top), Dark(sc, 80));
        RECT sr = SearchRect();
        GdiFillRect(s, sr, RGB(255, 255, 255));
        GdiRoundFrame(s, sr, 0, Active == -3 ? RGB(229, 195, 101) : RGB(171, 178, 190));
        RECT st = { sr.left + 5, sr.top + 1, sr.right - 22, sr.bottom - 1 };
        if (Search.Len || Active == -3) { Search.Font = Apxw.FontUi; Search.Color = RGB(0, 0, 0); OfcTextPaint(&Search, s, st, Active == -3, CaretOn); }
        else Txt(s, Apxw.FontUi, st.left, st.top + 3, "Search All Notebooks (Ctrl+E)", RGB(140, 146, 156));
        OfcGlyph(s, MakeRect(sr.right - 20, sr.top, 18, sr.bottom - sr.top), G_FIND, RGB(90, 96, 108));
        RECT rows = { lr.left, lr.top + SEARCH_H, lr.right, lr.bottom }, rc;
        IntersectRect(&rc, &rows, &x);
        GdiSetClip(s, &rc);
        if (Searching()) {
            CHAR h[64];
            _snprintf(h, sizeof(h), ResultCount == 1 ? "1 page found" : "%lu pages found", ResultCount);
            Txt(s, Apxw.FontUiBold, lr.left + 10, lr.top + SEARCH_H + 6, h, RGB(60, 66, 76));
            for (ULONG i = 0; i < ResultCount; i++) {
                RECT r = RowRect(i);
                if (r.top > lr.bottom) break;
                if (w->Hot == EL_ROW + (int)i) GdiFillRect(s, r, RGB(255, 245, 204));
                CHAR t[160], name[200];
                PageTitle(Books[Results[i].B]->Sec[Results[i].S]->Pages[Results[i].P], t, sizeof(t));
                _snprintf(name, sizeof(name), "%s", t);
                Txt(s, Apxw.FontUi, r.left + 10, r.top + 2, name, RGB(30, 36, 46));
                Txt(s, Apxw.FontSmall, r.left + 10, r.top + 19, Books[Results[i].B]->Sec[Results[i].S]->Name, RGB(110, 116, 126));
            }
        } else if (sec) {
            RECT np = NewPageRect();
            if (w->Hot == EL_NEWPAGE) GdiRoundRect(s, np, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(np.left + 4, np.top, 20, np.bottom - np.top), G_NEW, RGB(60, 66, 76));
            Txt(s, Apxw.FontUi, np.left + 28, np.top + 4, "New Page", RGB(30, 36, 46));
            for (ULONG i = 0; i < sec->Count; i++) {
                RECT r = RowRect(i);
                if (r.top > lr.bottom) break;
                if (i == CurPage) { GdiFillRect(s, r, RGB(255, 255, 255)); GdiFillRect(s, MakeRect(r.left, r.top, 3, r.bottom - r.top), Dark(sc, 75)); }
                else if (w->Hot == EL_ROW + (int)i) GdiFillRect(s, r, RGB(255, 245, 204));
                CHAR t[160];
                PageTitle(sec->Pages[i], t, sizeof(t));
                RECT lt = { r.left + 10, r.top, r.right - 6, r.bottom }, l2;
                IntersectRect(&l2, &lt, &rc);
                GdiSetClip(s, &l2);
                Txt(s, i == CurPage ? Apxw.FontUiBold : Apxw.FontUi, lt.left, r.top + 5, t, sec->Pages[i]->Title.Len ? RGB(30, 36, 46) : RGB(120, 126, 136));
                GdiSetClip(s, &rc);
            }
        }
        GdiSetClip(s, &clip);
    }
    /* the page */
    RECT cv = CanvasRect();
    RECT frame = { cv.left - 4, cv.top - 4, cv.right, cv.bottom + 4 };
    if (IntersectRect(&x, &clip, &frame)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, frame, Light(sc, 70));
        GdiFillRect(s, cv, PageColor | 0xFF000000u);
        IntersectRect(&x, &x, &cv);
        GdiSetClip(s, &x);
        NPAGE *p = Page();
        if (RuleLines) for (LONG y = OriginY() + 100; y < cv.bottom; y += 24) if (y > cv.top) GdiFillRect(s, MakeRect(cv.left, y, cv.right - cv.left, 1), RGB(197, 222, 244));
        if (p) {
            RECT t = TitleRect();
            p->Title.Font = OfcFont(DF_BODY, 20, FALSE, FALSE);
            p->Title.Color = RGB(0, 0, 0);
            if (!p->Title.Len && Active != -2) Txt(s, p->Title.Font, t.left, t.top + 2, "Page title", RGB(170, 176, 186));
            else OfcTextPaint(&p->Title, s, t, Active == -2, CaretOn);
            GdiFillRect(s, MakeRect(t.left, t.bottom + 2, t.right - t.left, 1), RGB(170, 176, 186));
            CHAR d[64], tm[32];
            OfcDateLong(p->Day, d, sizeof(d));
            _snprintf(tm, sizeof(tm), "%ld:%02ld %s", (p->Minute / 60 + 11) % 12 + 1, p->Minute % 60, p->Minute >= 720 ? "PM" : "AM");
            Txt(s, Apxw.FontSmall, t.left, t.bottom + 8, d, RGB(110, 116, 126));
            Txt(s, Apxw.FontSmall, t.left + FontMeasure(Apxw.FontSmall, d) + 18, t.bottom + 8, tm, RGB(110, 116, 126));
            for (ULONG i = 0; i < p->Count; i++) {
                NOTE *n = p->Notes[i];
                RECT r = NoteText(n);
                if (r.top > cv.bottom || r.bottom < cv.top) continue;
                if ((int)i == Active || (int)i == HotNote) {
                    RECT f = NoteFrame(n);
                    GdiRoundFrame(s, f, 0, (int)i == Active ? RGB(160, 166, 176) : RGB(205, 209, 216));
                    RECT grip = { f.left + 1, f.top + 1, f.right - 1, f.top + 8 };
                    GdiFillRect(s, grip, (int)i == Active ? RGB(214, 218, 225) : RGB(232, 235, 240));
                    for (LONG d2 = grip.left + (grip.right - grip.left) / 2 - 10; d2 < grip.left + (grip.right - grip.left) / 2 + 12; d2 += 4) GdiFillRect(s, MakeRect(d2, grip.top + 3, 2, 2), RGB(120, 126, 136));
                    GdiFillRect(s, MakeRect(f.right - 3, f.top + 10, 2, f.bottom - f.top - 14), RGB(214, 218, 225));
                }
                if (n->Pic.Data) OfcPicDraw(&n->Pic, s, r);
                else OfcTextPaint(&n->T, s, r, (int)i == Active, CaretOn);
            }
        }
        GdiSetClip(s, &clip);
    }
    CHAR left[160], right[40];
    NOTEBOOK *bk = Book();
    if (Status[0]) _snprintf(left, sizeof(left), "%s", Status);
    else _snprintf(left, sizeof(left), "%s  \xE2\x80\xBA  %s", bk ? bk->Name : "No notebook", sec ? sec->Name : "");
    _snprintf(right, sizeof(right), "%s", (sec && sec->Dirty) ? "Saving..." : "All changes kept");
    OfcPaintChrome(w, s, c, &Bar, left, right);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ editing */
static VOID Changed(VOID) { SECTION *s = Sec(); if (s) s->Dirty = TRUE; ChangedAt = ShTicks(); }
static VOID DropEmpty(VOID)
{
    /* leaving a note with nothing in it throws it away, as OneNote does */
    NPAGE *p = Page();
    NOTE *n = ActiveNote();
    if (p && n && !n->T.Len && !n->Pic.Data) {
        memmove(&p->Notes[Active], &p->Notes[Active + 1], sizeof(NOTE *) * (p->Count - Active - 1));
        p->Count--;
        FreeNote(n);
    }
    Active = -1;
    HotNote = -1;
}
static VOID GoTo(ULONG B, ULONG S, ULONG P)
{
    DropEmpty();
    SaveAll();
    if (B >= BookCount) return;
    CurBook = B;
    Books[B]->Expanded = TRUE;
    CurSec = MIN(S, Books[B]->Count ? Books[B]->Count - 1 : 0);
    SECTION *s = Sec();
    if (s && !s->Count) { AddPage(s, NULL); s->Dirty = TRUE; }
    CurPage = s ? MIN(P, s->Count - 1) : 0;
    ScrollY = 0;
    Status[0] = 0;
    ShInvalidateWindow(&Win);
}
static VOID NewPage(VOID)
{
    SECTION *s = Sec();
    if (!s || s->Count >= MAX_PAGES) return;
    DropEmpty();
    AddPage(s, NULL);
    CurPage = s->Count - 1;
    Active = -2;                        /* type the title */
    Changed();
    ScrollY = 0;
}
static VOID DeletePage(VOID)
{
    SECTION *s = Sec();
    NPAGE *p = Page();
    if (!s || !p) return;
    Active = -1;
    memmove(&s->Pages[CurPage], &s->Pages[CurPage + 1], sizeof(NPAGE *) * (s->Count - CurPage - 1));
    s->Count--;
    FreePage(p);
    if (!s->Count) AddPage(s, NULL);
    CurPage = MIN(CurPage, s->Count - 1);
    Changed();
}
static NOTE *StartNote(LONG X, LONG Y)
{
    NPAGE *p = Page();
    if (!p) return NULL;
    DropEmpty();
    LONG w = MIN(480, MAX(120, CanvasRect().right - OriginX() - X - 30));
    NOTE *n = AddNote(p, NewNote(X, Y, w));
    if (!n) return NULL;
    Active = (int)p->Count - 1;
    CaretOn = TRUE; CaretAt = ShTicks();
    return n;
}
static VOID InsertText(PCSTR t)
{
    NOTE *n = ActiveNote();
    NPAGE *p = Page();
    if (Active == -2 && p) { OfcTextInsert(&p->Title, t, (ULONG)strlen(t)); Changed(); return; }
    if (!n) {
        /* a new note under the others */
        LONG y = 90;
        for (ULONG i = 0; p && i < p->Count; i++) { RECT r = NoteText(p->Notes[i]); y = MAX(y, r.bottom - OriginY() + 24); }
        n = StartNote(0, y);
    }
    if (n) { OfcTextInsert(&n->T, t, (ULONG)strlen(t)); Changed(); }
}

typedef VOID (*NOTE_FN)(NOTE *n, ULONG a);
static VOID ForNote(NOTE_FN Fn, ULONG a) { NOTE *n = ActiveNote(); if (!n) return; Fn(n, a); n->T.Dirty = TRUE; Changed(); }
static VOID FnFamily(NOTE *n, ULONG a) { n->Family = (UCHAR)a; }
static VOID FnSize(NOTE *n, ULONG a) { n->Size = (UCHAR)a; }
static VOID FnGrow(NOTE *n, ULONG a) { LONG s = n->Size + (a ? (n->Size >= 20 ? 4 : 1) : (n->Size > 20 ? -4 : -1)); n->Size = (UCHAR)CLAMP(s, 8, 72); }
static VOID FnBold(NOTE *n, ULONG a) { UNREFERENCED_PARAMETER(a); n->Bold = !n->Bold; }
static VOID FnItalic(NOTE *n, ULONG a) { UNREFERENCED_PARAMETER(a); n->Italic = !n->Italic; }
static VOID FnColor(NOTE *n, ULONG a) { n->Color = a; }

static VOID Mark(CHAR m)
{
    NOTE *n = ActiveNote();
    if (!n) { InsertText(""); n = ActiveNote(); }
    if (!n) return;
    if (m) OfcTextToggleMark(&n->T, m);
    else {
        /* remove whatever tag the caret's paragraph has */
        ULONG i = n->T.Caret;
        while (i > 0 && n->T.Text[i - 1] != '\n') i--;
        if (i < n->T.Len && (n->T.Text[i] == OFC_MARK_TODO || n->T.Text[i] == OFC_MARK_DONE || n->T.Text[i] == OFC_MARK_BULLET || n->T.Text[i] == OFC_MARK_STAR))
            OfcTextToggleMark(&n->T, n->T.Text[i] == OFC_MARK_DONE ? OFC_MARK_TODO : n->T.Text[i]);
    }
    Changed();
}

static VOID PageText(OFC_BUF *b)
{
    NPAGE *p = Page();
    if (!p) return;
    OfcPut(b, p->Title.Text, p->Title.Len);
    OfcPuts(b, "\r\n\r\n");
    for (ULONG i = 0; i < p->Count; i++) {
        NOTE *n = p->Notes[i];
        for (ULONG k = 0; k < n->T.Len; k++) {
            CHAR ch = n->T.Text[k];
            if (ch == OFC_MARK_TODO) OfcPuts(b, "[ ] ");
            else if (ch == OFC_MARK_DONE) OfcPuts(b, "[x] ");
            else if (ch == OFC_MARK_BULLET) OfcPuts(b, "\xE2\x80\xA2 ");
            else if (ch == OFC_MARK_STAR) OfcPuts(b, "\xE2\x98\x85 ");
            else if (ch == '\n') OfcPuts(b, "\r\n");
            else OfcPut(b, &ch, 1);
        }
        OfcPuts(b, "\r\n\r\n");
    }
}

static VOID PictureDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    NPAGE *p = Page();
    if (!p) return;
    LONG y = 90;
    for (ULONG i = 0; i < p->Count; i++) { RECT r = NoteText(p->Notes[i]); y = MAX(y, r.bottom - OriginY() + 24); }
    NOTE *n = NewNote(0, y, 300);
    if (!n) return;
    if (!OfcPicLoadFile(&n->Pic, File)) { FreeNote(n); ShErrorBox(&Win, "Apex Notebook", "That picture couldn't be read. Apex Notebook takes PNG, JPEG, GIF and BMP pictures."); return; }
    n->PicW = MIN(n->Pic.W, 480);
    n->PicH = n->Pic.W ? n->PicW * n->Pic.H / n->Pic.W : 200;
    n->W = n->PicW;
    if (AddNote(p, n)) { DropEmpty(); Active = (int)p->Count - 1; Changed(); }
    ShInvalidateWindow(&Win);
}

static VOID NameDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text) return;
    ULONG what = (ULONG)(ULONG_PTR)Ctx;
    if (what >= 100 && what < 200) { MakeNotebook(Text, (LONG)(what - 100)); return; }
    NOTEBOOK *b = Book();
    if (!b) return;
    if (what == 1) {                                    /* a new section */
        SECTION *s = NewSection(b, Text);
        if (s) { AddPage(s, NULL); SaveSection(s); GoTo(CurBook, b->Count - 1, 0); }
    } else if (what == 2 && Sec()) {                    /* rename this section: a new file, then the old one goes */
        SECTION *s = Sec();
        WCHAR old[260], w[80];
        wcscpy(old, s->File);
        OfcToWide(w, 70, Text, (ULONG)strlen(Text));
        for (PWCHAR c = w; *c; c++) if (wcschr(L"\\/:*?\"<>|", *c)) *c = '_';
        wcscat(w, L".anb");
        ShJoinPath(s->File, ARRAYSIZE(s->File), b->Folder, w);
        if (!_wcsicmp(old, s->File)) return;
        if (SaveSection(s)) { OfcDeleteFile(old); _snprintf(s->Name, sizeof(s->Name), "%s", Text); PCHAR d = strrchr(s->Name, '.'); if (d && !_stricmp(d, ".anb")) *d = 0; }
        else wcscpy(s->File, old);
    }
    ShInvalidateWindow(&Win);
}

static VOID OpenDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    /* a section file: its folder is the notebook */
    WCHAR f[260];
    wcsncpy(f, File, 259);
    f[259] = 0;
    PWCHAR sl = wcsrchr(f, '\\');
    if (!sl) return;
    *sl = 0;
    CHAR leaf[260];
    OfcLeafUtf8(File, leaf, sizeof(leaf));
    NOTEBOOK *b = LoadBook(f);
    if (!b) { ShErrorBox(&Win, "Apex Notebook", "Apex Notebook can't open any more notebooks. Close one first."); return; }
    OfcAddRecent(&Bar, f);
    ULONG bi = 0, si = 0;
    for (ULONG i = 0; i < BookCount; i++) if (Books[i] == b) bi = i;
    for (ULONG k = 0; k < b->Count; k++) if (!_wcsicmp(b->Sec[k]->File, File)) si = k;
    GoTo(bi, si, 0);
}
static VOID OpenFolder(PCWSTR Folder)
{
    NOTEBOOK *b = LoadBook(Folder);
    if (!b) return;
    for (ULONG i = 0; i < BookCount; i++) if (Books[i] == b) GoTo(i, 0, 0);
}
static VOID CloseBook(ULONG i)
{
    if (i >= BookCount || BookCount < 2) { if (BookCount < 2) ShErrorBox(&Win, "Apex Notebook", "This is the only notebook that's open, so it stays."); return; }
    DropEmpty();
    SaveAll();
    FreeBook(Books[i]);
    memmove(&Books[i], &Books[i + 1], sizeof(NOTEBOOK *) * (BookCount - i - 1));
    BookCount--;
    GoTo(MIN(CurBook, BookCount - 1), 0, 0);
}

/* ------------------------------------------------------------ the Ribbon */
static CHAR SizeText[8];
static VOID GetState(int Id, OFC_STATE *s)
{
    NOTE *n = ActiveNote();
    switch (Id) {
    case ID_FONT: s->Text = OfcFamilies[n ? n->Family : DF_BODY].Name; break;
    case ID_SIZE: _snprintf(SizeText, sizeof(SizeText), "%u", n ? n->Size : 11); s->Text = SizeText; break;
    case ID_BOLD: s->Checked = n && n->Bold; break;
    case ID_ITALIC: s->Checked = n && n->Italic; break;
    case ID_COLOR: s->Color = n && n->Color ? n->Color : RGB(0, 0, 0); break;
    case ID_PAGECOLOR: s->Color = PageColor; break;
    case ID_RULES: s->Checked = RuleLines; break;
    case ID_DELNOTE: s->Disabled = !n; break;
    case ID_CUT: case ID_COPY: s->Disabled = !n && Active != -2; break;
    }
}
static CHAR InfoBuf[400];
static PCSTR Info(VOID)
{
    NOTEBOOK *b = Book();
    CHAR where[260] = "";
    if (b) ShUtf16ToUtf8(where, sizeof(where), b->Folder, (ULONG)wcslen(b->Folder));
    ULONG pages = 0;
    for (ULONG i = 0; b && i < b->Count; i++) pages += b->Sec[i]->Count;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Notebook\t%s\nLocation\t%s\nSections\t%lu\nPages\t%lu\nSaving\tEvery change is kept as you go", b ? b->Name : "None", where, b ? b->Count : 0, pages);
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

static VOID Execute(OFC_COMMAND *c)
{
    RECT r = c->Anchor;
    NOTE *n = ActiveNote();
    NPAGE *p = Page();
    Status[0] = 0;
    switch (c->Kind) {
    case OFC_CMD_NEW: {
        static const PCSTR names[] = { "New Notebook", "Personal", "School", "Work" };
        ShInputBox(&Win, "New Notebook", "Name the new notebook:", names[c->Index % 4], "Create", NULL, FALSE, NameDone, (PVOID)(ULONG_PTR)(100 + c->Index));
        return;
    }
    case OFC_CMD_OPEN: {
        WCHAR f[260];
        OfcDataFolder(L"Apex Notebooks", f, ARRAYSIZE(f));
        ShFileDialogEx(&Win, FALSE, "Open Notebook", f, NULL, L".anb", "Apex Notebook sections (.anb): pick any section of the notebook", OpenDone, NULL);
        return;
    }
    case OFC_CMD_RECENT: OpenFolder(c->Path); return;
    case OFC_CMD_CLOSE: CloseBook(CurBook); return;
    case OFC_CMD_EXIT: ShRequestClose(&Win); return;
    case OFC_CMD_ITEM: break;
    default: return;
    }
    switch (c->Id) {
    case ID_PASTE: { ULONG len; PCSTR t = ShGetClipboardText(&len); if (t) { PCHAR d = OfcStrDupN(t, len); if (d) { InsertText(d); ExFreePool(d); } } break; }
    case ID_COPY: case ID_CUT:
        if (n) { OfcTextCopy(&n->T); if (c->Id == ID_CUT) { OfcTextInsert(&n->T, "", 0); Changed(); } }
        else if (Active == -2 && p) { OfcTextCopy(&p->Title); if (c->Id == ID_CUT) { OfcTextInsert(&p->Title, "", 0); Changed(); } }
        break;
    case ID_FONT: case ID_FONTDLG: if (n) OfcFontList(&Win, OfcItemRect(&Bar, ShClientRect(&Win), ID_FONT), ID_FONT, n->Family); break;
    case ID_SIZE: if (n) OfcSizeList(&Win, r, ID_SIZE, n->Size); break;
    case ID_GROW: ForNote(FnGrow, 1); break;
    case ID_SHRINK: ForNote(FnGrow, 0); break;
    case ID_BOLD: ForNote(FnBold, 0); break;
    case ID_ITALIC: ForNote(FnItalic, 0); break;
    case ID_COLOR: if (c->Index == 1 || !n) OfcPaletteOpen(&Win, r, ID_COLOR, FALSE); else ForNote(FnColor, n->Color ? n->Color : RGB(192, 0, 0)); break;
    case ID_BULLETS: Mark(OFC_MARK_BULLET); break;
    case ID_TODO: Mark(OFC_MARK_TODO); break;
    case ID_STAR: Mark(OFC_MARK_STAR); break;
    case ID_CLEARTAG: Mark(0); break;
    case ID_FIND: DropEmpty(); Active = -3; break;
    case ID_NEWPAGE: NewPage(); break;
    case ID_NEWSECTION: ShInputBox(&Win, "New Section", "Name the new section:", "New Section", "Create", NULL, FALSE, NameDone, (PVOID)1); break;
    case ID_NEWNOTEBOOK: ShInputBox(&Win, "New Notebook", "Name the new notebook:", "New Notebook", "Create", NULL, FALSE, NameDone, (PVOID)100); break;
    case ID_PICTURE: {
        WCHAR f[260];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) wcscpy(f, L"\\SystemRoot\\MEDIA\\PICTURES");
        ShFileDialogEx(&Win, FALSE, "Insert Picture", f, NULL, NULL, "PNG, JPEG, GIF or BMP pictures", PictureDone, NULL);
        break;
    }
    case ID_DATE: case ID_TIME: case ID_DATETIME: {
        CHAR t[64], d[32];
        OfcNowText(t, sizeof(t));
        if (c->Id == ID_DATE) { OfcDateText(OfcToday(), d, sizeof(d)); InsertText(d); }
        else if (c->Id == ID_TIME) { PCHAR sp = strchr(t, ' '); InsertText(sp ? sp + 1 : t); }
        else InsertText(t);
        break;
    }
    case ID_PAGECOLOR: OfcPaletteOpen(&Win, r, ID_PAGECOLOR, FALSE); break;
    case ID_RULES: RuleLines = !RuleLines; break;
    case ID_COPYPAGE: case ID_MAILPAGE: {
        OFC_BUF b = { 0 };
        PageText(&b);
        if (b.Data) ShSetClipboardText(b.Data, b.Len);
        OfcBufFree(&b);
        if (c->Id == ID_MAILPAGE) {
            /* Apex Mail starts a message with the page in it (it takes the text from the Clipboard) */
            WCHAR exe[260];
            ShJoinPath(exe, ARRAYSIZE(exe), ExeFolder, L"MAIL.EXE");
            if (!NT_SUCCESS(ShRunProgramFile(exe, L"/compose-clipboard", FALSE))) _snprintf(Status, sizeof(Status), "The page is on the Clipboard: paste it into a message.");
        } else _snprintf(Status, sizeof(Status), "The page is on the Clipboard.");
        break;
    }
    case ID_DELPAGE: DeletePage(); break;
    case ID_DELNOTE: if (n) { OfcTextSet(&n->T, "", 0); OfcPicFree(&n->Pic); memset(&n->Pic, 0, sizeof(n->Pic)); DropEmpty(); Changed(); } break;
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT nav = NavRect();
    if (PtInRect(&nav, x, y)) {
        LONG yy = nav.top + 32;
        for (ULONG b = 0; b < BookCount; b++) {
            if (y >= yy && y < yy + 26) return EL_NAV + (int)b * 64;
            yy += 28;
            if (!Books[b]->Expanded) continue;
            for (ULONG k = 0; k < Books[b]->Count; k++) { if (y >= yy && y < yy + 24) return EL_NAV + (int)b * 64 + 1 + (int)k; yy += 25; }
            yy += 4;
        }
        return 0;
    }
    RECT tr = TabsRect();
    if (PtInRect(&tr, x, y)) {
        NOTEBOOK *bk = Book();
        LONG tx = tr.left + 8;
        for (ULONG k = 0; bk && k < bk->Count; k++) { LONG tw = TabW(bk->Sec[k]); if (x >= tx && x < tx + tw) return EL_TAB + (int)k; tx += tw + 2; }
        if (x >= tx && x < tx + 28) return EL_ADDSEC;
        return 0;
    }
    RECT lr = ListRect();
    if (PtInRect(&lr, x, y)) {
        RECT sr = SearchRect();
        if (PtInRect(&sr, x, y)) return EL_SEARCH;
        if (!Searching()) { RECT np = NewPageRect(); if (PtInRect(&np, x, y)) return EL_NEWPAGE; }
        ULONG cnt = Searching() ? ResultCount : Sec() ? Sec()->Count : 0;
        if (y < lr.top + SEARCH_H + 30) return 0;
        for (ULONG i = 0; i < cnt; i++) { RECT r = RowRect(i); if (PtInRect(&r, x, y)) return EL_ROW + (int)i; }
        return 0;
    }
    RECT cv = CanvasRect();
    if (!PtInRect(&cv, x, y)) return 0;
    NPAGE *p = Page();
    if (p) {
        for (int i = (int)p->Count - 1; i >= 0; i--) {
            RECT f = NoteFrame(p->Notes[i]);
            if (!PtInRect(&f, x, y)) continue;
            if (y < f.top + 10) return EL_GRIP + i;
            if (x >= f.right - 5) return EL_EDGE + i;
            return EL_NOTE + i;
        }
        RECT t = TitleRect();
        if (PtInRect(&t, x, y)) return EL_TITLE;
    }
    return EL_CANVAS;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id >= OFC_PALETTE && id <= OFC_PALETTE + 41) {
        if (id <= OFC_PALETTE + 40) {
            ULONG col;
            BOOLEAN has = OfcPaletteColor(id, &col);
            int f = OfcPaletteFor();
            OfcPaletteClose(w);
            if (f == ID_PAGECOLOR) PageColor = has ? col & 0xFFFFFF : RGB(255, 255, 255);
            else ForNote(FnColor, has ? col | 0xFF000000u : 0);
        }
        return;
    }
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        if (f == ID_FONT) ForNote(FnFamily, k == 1 ? DF_HEADINGS : k == 2 ? DF_BODY : (ULONG)(k - 4));
        else if (f == ID_SIZE && k < (LONG)OfcSizeCount) ForNote(FnSize, OfcSizes[k]);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    Status[0] = 0;
    if (id >= EL_NAV && id < EL_NAV + MAX_NB * 64) {
        ULONG b = (ULONG)(id - EL_NAV) / 64, k = (ULONG)(id - EL_NAV) % 64;
        if (!k) { if (b == CurBook || Books[b]->Expanded) Books[b]->Expanded = !Books[b]->Expanded; else GoTo(b, 0, 0); }
        else GoTo(b, k - 1, 0);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_TAB && id < EL_TAB + MAX_SEC) {
        if (Dbl && (ULONG)(id - EL_TAB) == CurSec) { ShInputBox(&Win, "Rename Section", "New name for the section:", Sec()->Name, "Rename", NULL, FALSE, NameDone, (PVOID)2); return; }
        GoTo(CurBook, (ULONG)(id - EL_TAB), 0);
        return;
    }
    if (id == EL_ADDSEC) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_NEWSECTION, -1 }; Execute(&cmd); return; }
    if (id == EL_NEWPAGE) { NewPage(); ShInvalidateWindow(w); return; }
    if (id == EL_SEARCH) { DropEmpty(); Active = -3; CaretOn = TRUE; CaretAt = ShTicks(); OfcTextClick(&Search, SearchRect(), x, y, FALSE, Dbl); ShInvalidateWindow(w); return; }
    if (id >= EL_ROW && id < EL_ROW + 200) {
        ULONG i = (ULONG)(id - EL_ROW);
        if (Searching()) { if (i < ResultCount) GoTo(Results[i].B, Results[i].S, Results[i].P); }
        else { DropEmpty(); SaveAll(); CurPage = i; ScrollY = 0; }
        ShInvalidateWindow(w);
        return;
    }
    NPAGE *p = Page();
    if (id == EL_TITLE && p) {
        if (Active != -2) DropEmpty();
        Active = -2;
        OfcTextClick(&p->Title, TitleRect(), x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_NOTE && id < EL_EDGE + MAX_NOTES && p) {
        int i = (id - EL_NOTE) % 100;
        if (i >= (int)p->Count) return;
        if (Active != i) { DropEmpty(); Active = i; }
        NOTE *n = p->Notes[i];
        if (!n->Pic.Data && id < EL_GRIP) {
            RECT r = NoteText(n);
            if (!OfcTextMarkAt(&n->T, r, x, y)) OfcTextClick(&n->T, r, x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl);
            else Changed();
        }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_CANVAS && p) {
        /* a click on an empty part of the page: a new note there */
        LONG nx = MAX(0, x - OriginX()), ny = MAX(60, y - OriginY());
        StartNote(nx, ny);
        ShInvalidateWindow(w);
        return;
    }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    NPAGE *p = Page();
    if (!p || OfcOverlayOpen()) return;
    if (Phase == DRAG_BEGIN) {
        DragKind = 0;
        if (id >= EL_GRIP && id < EL_GRIP + MAX_NOTES) DragKind = 1;
        else if (id >= EL_EDGE && id < EL_EDGE + MAX_NOTES) DragKind = 2;
        else if (id >= EL_NOTE && id < EL_NOTE + MAX_NOTES) DragKind = 3;
        else return;
        int i = (id - EL_NOTE) % 100;
        if (i >= (int)p->Count) { DragKind = 0; return; }
        if (Active != i) { DropEmpty(); Active = i; }
        NOTE *n = p->Notes[i];
        DragX = x; DragY = y; OrigX = n->X; OrigY = n->Y; OrigW = n->W;
        return;
    }
    NOTE *n = ActiveNote();
    if (!n || !DragKind) return;
    if (DragKind == 1) { n->X = MAX(0, OrigX + x - DragX); n->Y = MAX(56, OrigY + y - DragY); Changed(); }
    else if (DragKind == 2) { n->W = MAX(60, OrigW + x - DragX); if (n->Pic.Data) { n->PicH = n->Pic.W ? n->W * n->Pic.H / n->Pic.W : n->PicH; n->PicW = n->W; } n->T.Dirty = TRUE; Changed(); }
    else if (!n->Pic.Data) OfcTextDrag(&n->T, NoteText(n), x, y);
    if (Phase == DRAG_END) DragKind = 0;
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT lr = ListRect();
    if (ShMouseX >= lr.left) ListScroll = MAX(0, ListScroll - Delta * 52);
    else ScrollY = MAX(0, ScrollY - Delta * 60);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Alt && k->Shift && !k->Ctrl) {
        OFC_COMMAND cmd = { OFC_CMD_ITEM, 0, -1 };
        if (k->Code == 0x20) cmd.Id = ID_DATE; else if (k->Code == 0x14) cmd.Id = ID_TIME; else if (k->Code == 0x21) cmd.Id = ID_DATETIME;
        if (cmd.Id) { Execute(&cmd); return; }
    }
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    NPAGE *p = Page();
    NOTE *n = ActiveNote();
    if (k->Ctrl) {
        OFC_COMMAND cmd = { OFC_CMD_ITEM, 0, -1 };
        switch (k->Code) {
        case 0x31: cmd.Id = ID_NEWPAGE; break;                  /* Ctrl+N */
        case 0x14: cmd.Id = ID_NEWSECTION; break;               /* Ctrl+T */
        case 0x12: cmd.Id = ID_FIND; break;                     /* Ctrl+E */
        case 0x02: cmd.Id = ID_TODO; break;                     /* Ctrl+1 */
        case 0x03: cmd.Id = ID_STAR; break;                     /* Ctrl+2 */
        case 0x0B: cmd.Id = ID_CLEARTAG; break;                 /* Ctrl+0 */
        case 0x30: cmd.Id = ID_BOLD; break;
        case 0x17: cmd.Id = ID_ITALIC; break;
        case 0x2F: cmd.Id = ID_PASTE; break;
        case 0x2D: cmd.Id = ID_CUT; break;
        case 0x2E: if (Active == -3) { OfcTextCopy(&Search); return; } cmd.Id = ID_COPY; break;
        case 0x1F: SaveAll(); _snprintf(Status, sizeof(Status), "Apex Notebook keeps your notes as you go: they're already saved."); ShInvalidateWindow(w); return;
        }
        if (cmd.Id) { Execute(&cmd); return; }
    }
    if (Active == -3) {
        if (k->Code == 0x01) { OfcTextSet(&Search, "", 0); Active = -1; ResultCount = 0; ShInvalidateWindow(w); return; }
        if (k->Ch == '\n') { if (ResultCount) GoTo(Results[0].B, Results[0].S, Results[0].P); return; }
        OfcTextKey(&Search, k);
        if (OfcTextChanged(&Search)) { RunSearch(); ListScroll = 0; }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (Active == -2 && p) {
        if (k->Ch == '\n' || k->Code == 0x50) {             /* Enter or Down: into the first note */
            if (p->Count) Active = 0; else StartNote(0, 90);
            NOTE *f = ActiveNote();
            if (f) f->T.Caret = f->T.Anchor = 0;
        } else if (k->Code == 0x01) Active = -1;
        else { OfcTextKey(&p->Title, k); if (OfcTextChanged(&p->Title)) Changed(); }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (n) {
        if (k->Code == 0x01) { DropEmpty(); ShInvalidateWindow(w); return; }
        if (!n->Pic.Data) { OfcTextKey(&n->T, k); if (OfcTextChanged(&n->T)) Changed(); }
        else if (k->Code == 0x53 || k->Ch == '\b') { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_DELNOTE, -1 }; Execute(&cmd); return; }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    /* typing with nothing picked starts a note */
    if (p && ((UCHAR)k->Ch >= 32)) { CHAR t[2] = { k->Ch, 0 }; InsertText(t); ShInvalidateWindow(w); return; }
    if (k->Code == 0x49 && CurPage) { DropEmpty(); CurPage--; ShInvalidateWindow(w); }
    if (k->Code == 0x51 && Sec() && CurPage + 1 < Sec()->Count) { DropEmpty(); CurPage++; ShInvalidateWindow(w); }
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id >= EL_NAV && id < EL_NAV + MAX_NB * 64) {
        ULONG b = (ULONG)(id - EL_NAV) / 64, k = (ULONG)(id - EL_NAV) % 64;
        MenuTarget = id - EL_NAV;
        if (!k) { static PCSTR const m[] = { "New Section", "Close This Notebook" }; if (b != CurBook) GoTo(b, 0, 0); OfcMenu(w, x, y, m, 2, M_NB, -1); }
        else { static PCSTR const m[] = { "Rename", "Delete", "Section Color" }; GoTo(b, k - 1, 0); OfcMenu(w, x, y, m, 3, M_SEC, -1); }
    } else if (id >= EL_TAB && id < EL_TAB + MAX_SEC) {
        static PCSTR const m[] = { "Rename", "Delete", "Section Color" };
        GoTo(CurBook, (ULONG)(id - EL_TAB), 0);
        OfcMenu(w, x, y, m, 3, M_SEC, -1);
    } else if (id >= EL_ROW && id < EL_ROW + MAX_PAGES && !Searching()) {
        static PCSTR const m[] = { "New Page", "Delete Page" };
        DropEmpty();
        CurPage = (ULONG)(id - EL_ROW);
        OfcMenu(w, x, y, m, 2, M_PAGE, -1);
    }
    ShInvalidateWindow(w);
}

static VOID SecDeleteDone(PVOID Ctx, int Choice)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Choice != 0) return;
    NOTEBOOK *b = Book();
    SECTION *s = Sec();
    if (!b || !s) return;
    OfcDeleteFile(s->File);
    FreeSec(s);
    memmove(&b->Sec[CurSec], &b->Sec[CurSec + 1], sizeof(SECTION *) * (b->Count - CurSec - 1));
    b->Count--;
    Active = -1;
    if (!b->Count) { SECTION *n = NewSection(b, "New Section"); if (n) AddPage(n, NULL); }
    GoTo(CurBook, MIN(CurSec, b->Count - 1), 0);
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    OFC_COMMAND cmd = { OFC_CMD_ITEM, 0, -1 };
    switch (Cmd) {
    case M_NB: cmd.Id = ID_NEWSECTION; Execute(&cmd); break;
    case M_NB + 1: CloseBook((ULONG)MenuTarget / 64); break;
    case M_SEC: if (Sec()) ShInputBox(&Win, "Rename Section", "New name for the section:", Sec()->Name, "Rename", NULL, FALSE, NameDone, (PVOID)2); break;
    case M_SEC + 1:
        if (Sec()) {
            CHAR q[160];
            _snprintf(q, sizeof(q), "Delete the section \"%s\" and every page in it?", Sec()->Name);
            static PCSTR const b[] = { "Delete", "Cancel" };
            ShMessageBox(&Win, "Apex Notebook", q, MB_ICON_WARNING, b, 2, 1, 1, SecDeleteDone, NULL);
        }
        break;
    case M_SEC + 2: if (Sec()) { Sec()->Color = SecColors[(ShTicks() / 7) % ARRAYSIZE(SecColors)] | 0xFF000000u; Changed(); } break;
    case M_PAGE: NewPage(); break;
    case M_PAGE + 1: DeletePage(); break;
    }
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    /* keep the changes a moment after the typing stops */
    SECTION *s = Sec();
    if (s && s->Dirty && ShTicks() - ChangedAt > 1200) { SaveAll(); ShInvalidateWindow(w); }
    if (Active != -1 && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
    /* the frame around the note under the pointer */
    int hn = -1;
    if (w->Hot >= EL_NOTE && w->Hot < EL_EDGE + MAX_NOTES) hn = (w->Hot - EL_NOTE) % 100;
    if (hn != HotNote) { HotNote = hn; ShInvalidateWindow(w); }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    DropEmpty();
    SaveAll();
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Search, NULL);
        Search.SingleLine = TRUE;
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"NOTEBO16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 700;
        Win.MinH = 420;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.ContextMenu = ContextMenu;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        Win.Title = "Apex Notebook";
        wcsncpy(ExeFolder, Args->Folder, 259);
        LoadAllBooks();
        ShRegisterWindow(&Win);
        GoTo(0, 0, 0);
    }
    if (Args->Document) {
        if (OfcHasExt(Args->Document, L".anb")) OpenDone(NULL, Args->Document);
        else OpenFolder(Args->Document);
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
