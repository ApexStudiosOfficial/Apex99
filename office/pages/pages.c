/*
 * pages.c - Apex Pages, Apex Office's web site editor (like FrontPage, in Office 2010's clothes).
 *
 * A site is a folder of pages (Documents\My Web Sites\<site>), listed in the Folder List. Pages
 * open in tabs, in Design view (type into the page as it will look), Code view (the HTML itself)
 * or Split view (both). Headings, paragraphs, bulleted lists, bold, italic, links, pictures,
 * tables and lines go in from the Ribbon; a theme gives the whole site its colors and fonts
 * through style.css. Preview in Browser shows the page in the web browser, and Publish copies
 * the site to a folder (a web server's, a USB stick).
 *
 * The HTML is always the page: Design view reads it into blocks, and editing a block writes
 * that block's HTML again, so hand-written code is left alone.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Empty Web Site", "Personal Web Site", "Small Business", "Photo Gallery", "One Page Site" };
static const OFC_APP App = { "Apex Pages", RGB(70, 132, 46), RGB(48, 100, 30), OBS_SAVE | OBS_OPEN | OBS_CLOSE | OBS_INFO | OBS_NEW | OBS_HELP | OBS_EXIT,
                             Templates, ARRAYSIZE(Templates), G_PAGESAPP, "Make web sites, and put them on the web" };

#define LIST_W  200
#define TABS_H  25
#define VIEWS_H 26
#define MAX_TABS 8
#define MAX_FILES 200
#define MAX_BLOCKS 400

typedef struct _THEMEW { PCSTR Name; ULONG Back, Text, Heading, Link, Accent; PCSTR Font, HeadFont; UCHAR Fam, HeadFam; } THEMEW;
static const THEMEW Themes[] = {
    { "Clean", RGB(255, 255, 255), RGB(34, 34, 34), RGB(31, 73, 125), RGB(0, 102, 204), RGB(79, 129, 189), "Calibri, Carlito, sans-serif", "Cambria, Caladea, serif", DF_BODY, DF_HEADINGS },
    { "Garden", RGB(250, 252, 245), RGB(40, 50, 30), RGB(79, 98, 40), RGB(118, 146, 60), RGB(155, 187, 89), "Georgia, serif", "Georgia, serif", DF_BOOK, DF_OLDSTYLE },
    { "Ocean", RGB(240, 248, 252), RGB(20, 40, 50), RGB(23, 92, 120), RGB(30, 130, 170), RGB(75, 172, 198), "Verdana, sans-serif", "Trebuchet MS, sans-serif", DF_GOTHIC, DF_MODERN },
    { "Sunset", RGB(255, 250, 244), RGB(60, 30, 20), RGB(192, 80, 77), RGB(210, 100, 40), RGB(247, 150, 70), "Book Antiqua, Palatino, serif", "Rockwell, serif", DF_BOOK, DF_POSTER },
    { "Night", RGB(32, 36, 44), RGB(220, 224, 230), RGB(130, 200, 255), RGB(255, 200, 90), RGB(80, 140, 220), "Segoe UI, sans-serif", "Segoe UI, sans-serif", DF_SANS, DF_GEOMETRIC },
};

/* ------------------------------------------------------------ the site */
static WCHAR Site[260];
static CHAR SiteName[80];
static int Theme;
typedef struct { WCHAR Name[96]; BOOLEAN Folder, Child; } SFILE;
static SFILE Files[MAX_FILES];
static ULONG FileCount;
static int SelFile = -1;

typedef struct _PAGE {
    WCHAR Path[300];
    CHAR Name[96];
    OFC_TEXT Code;
    BOOLEAN Modified;
    LONG ScrollY;
    int View;                           /* 0 design, 1 split, 2 code */
} PAGE;
static PAGE *Tabs_[MAX_TABS];
static ULONG TabCount;
static int CurTab = -1;
static BOOLEAN ShowList = TRUE;
static CHAR Status[260];
static OFC_BAR Bar;
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static int Focus;                       /* 0 design (a block), 1 code */

/* Design view's blocks */
enum { B_P, B_H1, B_H2, B_H3, B_LI, B_HR, B_IMG, B_TABLE, B_PRE };
typedef struct _BLOCK {
    UCHAR Kind;
    UCHAR Align;                        /* 0 left 1 centre 2 right */
    ULONG Outer, OuterEnd;              /* the source of the whole block */
    ULONG Inner, InnerEnd;              /* its content */
    CHAR Src[200];                      /* a picture */
    RECT R;
} BLOCK;
static BLOCK Blocks[MAX_BLOCKS];
static ULONG BlockCount;
static CHAR PageTitle[160];
static int EditBlock = -1;
static OFC_TEXT Ed;
static PCHAR EdOriginal;                /* the plain text when editing started */

static PAGE *Cur(VOID) { return CurTab >= 0 && (ULONG)CurTab < TabCount ? Tabs_[CurTab] : NULL; }

enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_BOLD, ID_ITALIC, ID_UNDERLINE, ID_STYLE, ID_ALEFT, ID_ACENTER, ID_ARIGHT, ID_BULLETS, ID_NEWPAGE,
    ID_LINK, ID_LINKBAR, ID_PICTURE, ID_TABLE, ID_HR, ID_DATE, ID_THEME, ID_TITLE, ID_PUBLISH, ID_PREVIEW, ID_DESIGN, ID_SPLIT, ID_CODE, ID_FOLDERLIST,
    ID_SAVE, ID_UNDO,
};
enum { M_STYLE = 2000, M_THEME = 2100, M_FILE = 2200 };
enum { EL_FILE = 3000, EL_TAB = 3300, EL_TABX = 3320, EL_VIEW = 3340, EL_BLOCK = 0x10000, EL_DESIGN = 3400, EL_CODE = 3401 };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)" },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM FontItems[] = {
    { ID_BOLD, OB_BUTTON, G_BOLD, OF_NOLABEL, NULL, 0, "Bold (Ctrl+B)\nMake the selected text bold: <b>." },
    { ID_ITALIC, OB_BUTTON, G_ITALIC, OF_NOLABEL, NULL, 0, "Italic (Ctrl+I)\n<i>" },
    { ID_UNDERLINE, OB_BUTTON, G_UNDERLINE, OF_NOLABEL, NULL, 0, "Underline (Ctrl+U)\n<u>" },
};
static const OFC_ITEM ParaItems[] = {
    { ID_STYLE, OB_DROP, 0, 0, "Paragraph", 120, "Style\nA heading, a paragraph or a list item." },
    { ID_ALEFT, OB_TOGGLE, G_ALEFT, OF_NOLABEL | OF_ROW, NULL, 0, "Align Left" },
    { ID_ACENTER, OB_TOGGLE, G_ACENTER, OF_NOLABEL, NULL, 0, "Center" },
    { ID_ARIGHT, OB_TOGGLE, G_ARIGHT, OF_NOLABEL, NULL, 0, "Align Right" },
    { ID_BULLETS, OB_BUTTON, G_BULLETS, OF_NOLABEL, NULL, 0, "Bullets\nMake it a bulleted list item." },
};
static const OFC_GROUP HomeGroups[] = { OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Font", FontItems, 0), OFC_GROUP_OF("Paragraph", ParaItems, 0) };
static const OFC_ITEM PageItems[] = { { ID_NEWPAGE, OB_BUTTON, G_PAGE, OF_LARGE, "New\nPage", 0, "New Page (Ctrl+N)\nAdd a page to the site." } };
static const OFC_ITEM LinkItems[] = {
    { ID_LINK, OB_BUTTON, G_LINK, OF_LARGE, "Hyperlink", 0, "Hyperlink (Ctrl+K)\nLink the selected text to a page or a web address." },
    { ID_LINKBAR, OB_BUTTON, G_LIST, OF_LARGE, "Link\nBar", 0, "Link Bar\nLinks to every page of the site, for getting around." },
};
static const OFC_ITEM IllusItems[] = { { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Picture\nPut a picture on the page (it's copied into the site's images folder)." } };
static const OFC_ITEM ElemItems[] = {
    { ID_TABLE, OB_BUTTON, G_TABLE, OF_LARGE, "Table", 0, "Table\nA table of three rows and three columns." },
    { ID_HR, OB_BUTTON, G_HRULE, 0, "Horizontal Line", 0, "Horizontal Line\n<hr>" },
    { ID_DATE, OB_BUTTON, G_DATETIME, OF_ROW, "Date and Time", 0, "Date and Time" },
};
static const OFC_GROUP InsertGroups[] = { OFC_GROUP_OF("Pages", PageItems, 0), OFC_GROUP_OF("Links", LinkItems, 0), OFC_GROUP_OF("Illustrations", IllusItems, 0), OFC_GROUP_OF("Elements", ElemItems, 0) };
static const OFC_ITEM ThemeItems[] = { { ID_THEME, OB_MENU, G_THEME, OF_LARGE, "Themes", 0, "Themes\nThe colors and fonts of the whole site (style.css)." } };
static const OFC_ITEM TitleItems[] = { { ID_TITLE, OB_BUTTON, G_HEADING, OF_LARGE, "Page\nTitle", 0, "Page Title\nWhat the browser's tab says: <title>." } };
static const OFC_GROUP DesignGroups[] = { OFC_GROUP_OF("Themes", ThemeItems, 0), OFC_GROUP_OF("Page", TitleItems, 0) };
static const OFC_ITEM SiteItems[] = {
    { ID_PREVIEW, OB_BUTTON, G_WEB, OF_LARGE, "Preview in\nBrowser", 0, "Preview in Browser (F12)\nSave the page and look at it in the web browser." },
    { ID_PUBLISH, OB_BUTTON, G_PUBLISH, OF_LARGE, "Publish\nSite", 0, "Publish Site\nCopy the whole site to a folder: a web server's, or a USB stick." },
};
static const OFC_GROUP SiteGroups[] = { OFC_GROUP_OF("Site", SiteItems, 0) };
static const OFC_ITEM ViewItems[] = {
    { ID_DESIGN, OB_TOGGLE, G_LAYOUT, OF_LARGE, "Design", 0, "Design View\nThe page as it will look." },
    { ID_SPLIT, OB_TOGGLE, G_SPLIT, OF_LARGE, "Split", 0, "Split View\nThe code above, the page below." },
    { ID_CODE, OB_TOGGLE, G_CODE, OF_LARGE, "Code", 0, "Code View\nThe HTML." },
};
static const OFC_ITEM PaneItems[] = { { ID_FOLDERLIST, OB_CHECK, 0, 0, "Folder List", 0, "Folder List\nThe site's files, on the left." } };
static const OFC_GROUP ViewGroups[] = { OFC_GROUP_OF("Page Views", ViewItems, 0), OFC_GROUP_OF("Panes", PaneItems, 0) };
static const OFC_TAB Tabs[] = {
    OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsertGroups), OFC_TAB_OF("Design", DesignGroups), OFC_TAB_OF("Site", SiteGroups), OFC_TAB_OF("View", ViewGroups),
};
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" },
    { ID_PREVIEW, OB_BUTTON, G_WEB, 0, "Preview in Browser", 0, "Preview in Browser (F12)" },
};

/* ------------------------------------------------------------ text helpers */
static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtIn(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c)
{
    RECT clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    FontDraw(s, f, r.left + 4, r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
    GdiSetClip(s, &clip);
}
static VOID EscapeHtml(OFC_BUF *b, PCSTR s, ULONG n)
{
    for (ULONG i = 0; i < n; i++) {
        CHAR c = s[i];
        if (c == '&') OfcPuts(b, "&amp;"); else if (c == '<') OfcPuts(b, "&lt;"); else if (c == '>') OfcPuts(b, "&gt;");
        else if (c == '\n') OfcPuts(b, "<br>");
        else OfcPut(b, &c, 1);
    }
}

/* ------------------------------------------------------------ the site's files */
static VOID EachFile(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    BOOLEAN child = Ctx != NULL;
    if (FileCount >= MAX_FILES || wcslen(Name) >= 90 || Name[0] == '.') return;
    SFILE *f = &Files[FileCount++];
    if (child) _snwprintf(f->Name, 96, L"%s\\%s", (PCWSTR)Ctx, Name); else wcscpy(f->Name, Name);
    f->Folder = Folder;
    f->Child = child;
}
static int FileOrder(SFILE *a, SFILE *b)
{
    /* folders first, then index.html, then by name */
    if (a->Folder != b->Folder) return a->Folder ? -1 : 1;
    BOOLEAN ai = !_wcsicmp(a->Name, L"index.html"), bi = !_wcsicmp(b->Name, L"index.html");
    if (ai != bi) return ai ? -1 : 1;
    return _wcsicmp(a->Name, b->Name);
}
static VOID LoadFiles(VOID)
{
    FileCount = 0;
    if (!Site[0]) return;
    OfcListFolder(Site, EachFile, NULL);
    for (ULONG i = 1; i < FileCount; i++) { SFILE t = Files[i]; ULONG k = i; while (k > 0 && FileOrder(&Files[k - 1], &t) > 0) { Files[k] = Files[k - 1]; k--; } Files[k] = t; }
    /* one level down: images\ and the like */
    ULONG top = FileCount;
    SFILE *more = OfcAlloc(sizeof(SFILE) * MAX_FILES);
    if (!more) return;
    ULONG mn = 0;
    for (ULONG i = 0; i < top; i++) {
        more[mn++] = Files[i];
        if (!Files[i].Folder) continue;
        WCHAR sub[300];
        ShJoinPath(sub, ARRAYSIZE(sub), Site, Files[i].Name);
        ULONG before = FileCount;
        OfcListFolder(sub, EachFile, Files[i].Name);
        for (ULONG k = before; k < FileCount && mn < MAX_FILES; k++) more[mn++] = Files[k];
        FileCount = before;
    }
    memcpy(Files, more, sizeof(SFILE) * mn);
    FileCount = mn;
    ExFreePool(more);
}
static VOID SiteIni(PWCHAR Out) { ShJoinPath(Out, 300, Site, L".apexsite"); }
static VOID SaveSiteIni(VOID) { WCHAR p[300]; CHAR t[32]; SiteIni(p); _snprintf(t, sizeof(t), "theme=%d\r\n", Theme); IoWriteWholeFile(p, t, (ULONG)strlen(t)); }
static VOID WriteCss(VOID)
{
    const THEMEW *t = &Themes[Theme];
    CHAR css[1600];
    #define C3(c) (int)(((c) >> 16) & 255), (int)(((c) >> 8) & 255), (int)((c) & 255)
    _snprintf(css, sizeof(css),
              "/* Apex Pages theme: %s */\r\n"
              "body { background: #%02x%02x%02x; color: #%02x%02x%02x; font-family: %s; font-size: 15px; line-height: 1.5; max-width: 860px; margin: 0 auto; padding: 24px; }\r\n"
              "h1, h2, h3 { color: #%02x%02x%02x; font-family: %s; }\r\n"
              "a { color: #%02x%02x%02x; }\r\n"
              "hr { border: 0; border-top: 2px solid #%02x%02x%02x; }\r\n"
              "ul.nav { list-style: none; padding: 8px 0; margin: 0 0 16px 0; border-bottom: 3px solid #%02x%02x%02x; }\r\n"
              "ul.nav li { display: inline; margin-right: 18px; }\r\n"
              "table { border-collapse: collapse; } td, th { border: 1px solid #%02x%02x%02x; padding: 4px 10px; }\r\n"
              "img { max-width: 100%%; }\r\n",
              t->Name, C3(t->Back), C3(t->Text), t->Font, C3(t->Heading), t->HeadFont, C3(t->Link), C3(t->Accent), C3(t->Accent), C3(t->Accent));
    WCHAR p[300];
    ShJoinPath(p, ARRAYSIZE(p), Site, L"style.css");
    IoWriteWholeFile(p, css, (ULONG)strlen(css));
}

/* ------------------------------------------------------------ parsing the page into blocks */
static BOOLEAN TagIs(PCSTR p, PCSTR Name)
{
    ULONG n = (ULONG)strlen(Name);
    return !_strnicmp(p, Name, n) && (p[n] == '>' || p[n] == ' ' || p[n] == '/' || p[n] == '\t' || p[n] == '\r' || p[n] == '\n');
}
static ULONG TagEnd(PCSTR s, ULONG i, ULONG n) { while (i < n && s[i] != '>') i++; return i < n ? i + 1 : n; }
static VOID Attr(PCSTR Tag, ULONG Len, PCSTR Name, PCHAR Out, ULONG Size)
{
    Out[0] = 0;
    ULONG nl = (ULONG)strlen(Name);
    for (ULONG i = 0; i + nl < Len; i++) {
        if (_strnicmp(Tag + i, Name, nl) || Tag[i + nl] != '=' || (i && Tag[i - 1] != ' ' && Tag[i - 1] != '\t' && Tag[i - 1] != '"')) continue;
        PCSTR v = Tag + i + nl + 1;
        CHAR q = *v == '"' || *v == '\'' ? *v++ : 0;
        ULONG k = 0;
        while (v + k < Tag + Len && (q ? v[k] != q : v[k] != ' ' && v[k] != '>')) k++;
        _snprintf(Out, Size, "%.*s", (int)MIN(k, Size - 1), v);
        return;
    }
}
static UCHAR AlignOf(PCSTR Tag, ULONG Len)
{
    CHAR st[160], al[20];
    Attr(Tag, Len, "style", st, sizeof(st));
    Attr(Tag, Len, "align", al, sizeof(al));
    if (OfcStrIStr(st, "center") || !OfcStrICmp(al, "center")) return 1;
    if (OfcStrIStr(st, "text-align:right") || OfcStrIStr(st, "text-align: right") || !OfcStrICmp(al, "right")) return 2;
    return 0;
}
static VOID Parse(VOID)
{
    BlockCount = 0;
    PageTitle[0] = 0;
    PAGE *p = Cur();
    if (!p) return;
    PCSTR s = p->Code.Text ? p->Code.Text : "";
    ULONG n = p->Code.Len, i = 0;
    /* the title */
    for (ULONG k = 0; k + 7 < n; k++) if (!_strnicmp(s + k, "<title>", 7)) {
        ULONG a = k + 7, b = a;
        while (b + 8 <= n && _strnicmp(s + b, "</title>", 8)) b++;
        _snprintf(PageTitle, sizeof(PageTitle), "%.*s", (int)MIN(b - a, (ULONG)sizeof(PageTitle) - 1), s + a);
        break;
    }
    /* from <body> on (or the start, for a fragment) */
    for (ULONG k = 0; k + 5 < n; k++) if (!_strnicmp(s + k, "<body", 5)) { i = TagEnd(s, k, n); break; }
    ULONG textStart = (ULONG)-1;
    while (i < n && BlockCount < MAX_BLOCKS) {
        if (s[i] == '<') {
            PCSTR t = s + i + 1;
            static const struct { PCSTR Name; UCHAR Kind; } blocks[] = {
                { "h1", B_H1 }, { "h2", B_H2 }, { "h3", B_H3 }, { "h4", B_H3 }, { "h5", B_H3 }, { "h6", B_H3 }, { "p", B_P }, { "li", B_LI },
                { "pre", B_PRE }, { "blockquote", B_P }, { "address", B_P }, { "dt", B_P }, { "dd", B_P },
            };
            int kind = -1;
            PCSTR name = NULL;
            for (ULONG b = 0; b < ARRAYSIZE(blocks); b++) if (TagIs(t, blocks[b].Name)) { kind = blocks[b].Kind; name = blocks[b].Name; break; }
            BOOLEAN closing = t[0] == '/';
            if (!closing && !_strnicmp(t, "!--", 3)) { while (i + 3 <= n && strncmp(s + i, "-->", 3)) i++; i += 3; continue; }
            if (kind >= 0 || TagIs(t, "hr") || TagIs(t, "img") || TagIs(t, "table") || TagIs(t, "/body") || TagIs(t, "script") || TagIs(t, "style")) {
                /* any loose text before it is a paragraph of its own */
                if (textStart != (ULONG)-1) {
                    BLOCK *b = &Blocks[BlockCount++];
                    memset(b, 0, sizeof(*b));
                    b->Kind = B_P; b->Outer = b->Inner = textStart; b->OuterEnd = b->InnerEnd = i;
                    textStart = (ULONG)-1;
                    if (BlockCount >= MAX_BLOCKS) break;
                }
            }
            if (TagIs(t, "/body")) break;
            if (TagIs(t, "script") || TagIs(t, "style")) {
                CHAR close[16];
                _snprintf(close, sizeof(close), "</%s", TagIs(t, "script") ? "script" : "style");
                while (i < n && _strnicmp(s + i, close, strlen(close))) i++;
                i = TagEnd(s, i, n);
                continue;
            }
            if (kind >= 0) {
                BLOCK *b = &Blocks[BlockCount++];
                memset(b, 0, sizeof(*b));
                b->Kind = (UCHAR)kind;
                b->Outer = i;
                ULONG te = TagEnd(s, i, n);
                b->Align = AlignOf(s + i, te - i);
                b->Inner = te;
                /* to its closing tag, or the next block's start */
                CHAR close[16];
                _snprintf(close, sizeof(close), "</%s", name);
                ULONG k = te;
                while (k < n) {
                    if (s[k] == '<' && (!_strnicmp(s + k, close, strlen(close)) || (kind == B_P && (TagIs(s + k + 1, "p") || TagIs(s + k + 1, "h1") || TagIs(s + k + 1, "h2") || TagIs(s + k + 1, "ul") || TagIs(s + k + 1, "table") || TagIs(s + k + 1, "div") || TagIs(s + k + 1, "/div")))
                                        || (kind == B_LI && (TagIs(s + k + 1, "li") || TagIs(s + k + 1, "/ul") || TagIs(s + k + 1, "/ol"))))) break;
                    k++;
                }
                b->InnerEnd = k;
                b->OuterEnd = k < n && !_strnicmp(s + k, close, strlen(close)) ? TagEnd(s, k, n) : k;
                /* a paragraph that's only a picture is the picture */
                if (kind == B_P) {
                    ULONG a = b->Inner;
                    while (a < b->InnerEnd && (s[a] == ' ' || s[a] == '\r' || s[a] == '\n' || s[a] == '\t')) a++;
                    if (a < b->InnerEnd && TagIs(s + a + 1, "img")) {
                        ULONG e = TagEnd(s, a, n), z = e;
                        while (z < b->InnerEnd && (s[z] == ' ' || s[z] == '\r' || s[z] == '\n' || s[z] == '\t')) z++;
                        if (z >= b->InnerEnd) { b->Kind = B_IMG; Attr(s + a, e - a, "src", b->Src, sizeof(b->Src)); }
                    }
                }
                i = b->OuterEnd;
                continue;
            }
            if (TagIs(t, "hr") || TagIs(t, "img")) {
                BLOCK *b = &Blocks[BlockCount++];
                memset(b, 0, sizeof(*b));
                ULONG te = TagEnd(s, i, n);
                b->Kind = TagIs(t, "hr") ? B_HR : B_IMG;
                b->Outer = b->Inner = i; b->OuterEnd = b->InnerEnd = te;
                if (b->Kind == B_IMG) Attr(s + i, te - i, "src", b->Src, sizeof(b->Src));
                i = te;
                continue;
            }
            if (TagIs(t, "table")) {
                BLOCK *b = &Blocks[BlockCount++];
                memset(b, 0, sizeof(*b));
                b->Kind = B_TABLE;
                b->Outer = b->Inner = i;
                ULONG k = i;
                while (k + 8 <= n && _strnicmp(s + k, "</table>", 8)) k++;
                b->InnerEnd = k;
                b->OuterEnd = k + 8 <= n ? k + 8 : n;
                i = b->OuterEnd;
                continue;
            }
            /* other tags (div, ul, span, b...) are containers or inline: carry on into them */
            if (textStart == (ULONG)-1 && !closing && (TagIs(t, "b") || TagIs(t, "strong") || TagIs(t, "i") || TagIs(t, "em") || TagIs(t, "a") || TagIs(t, "span") || TagIs(t, "u"))) textStart = i;
            i = TagEnd(s, i, n);
            continue;
        }
        if (textStart == (ULONG)-1 && s[i] != ' ' && s[i] != '\r' && s[i] != '\n' && s[i] != '\t') textStart = i;
        i++;
    }
    if (textStart != (ULONG)-1 && BlockCount < MAX_BLOCKS) {
        BLOCK *b = &Blocks[BlockCount++];
        memset(b, 0, sizeof(*b));
        b->Kind = B_P; b->Outer = b->Inner = textStart; b->OuterEnd = b->InnerEnd = i;
    }
}

/* the plain text of a block's HTML, and where each character came from */
static ULONG PlainText(PCSTR s, ULONG a, ULONG b, PCHAR Out, ULONG Size, PULONG Map)
{
    ULONG o = 0;
    BOOLEAN space = FALSE;
    for (ULONG i = a; i < b && o + 4 < Size;) {
        if (s[i] == '<') {
            if (TagIs(s + i + 1, "br")) { if (Map) Map[o] = i; Out[o++] = '\n'; space = FALSE; }
            i = TagEnd(s, i, b);
            continue;
        }
        if (s[i] == '&') {
            static const struct { PCSTR E; PCSTR R; } e[] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&nbsp;", " " }, { "&#39;", "'" }, { "&copy;", "\xC2\xA9" }, { "&mdash;", "\xE2\x80\x94" } };
            BOOLEAN done = FALSE;
            for (ULONG k = 0; k < ARRAYSIZE(e) && !done; k++) {
                ULONG l = (ULONG)strlen(e[k].E);
                if (!_strnicmp(s + i, e[k].E, l)) { for (PCSTR r = e[k].R; *r && o + 4 < Size; r++) { if (Map) Map[o] = i; Out[o++] = *r; } i += l; done = TRUE; }
            }
            if (done) { space = FALSE; continue; }
        }
        CHAR c = s[i];
        if (c == '\r' || c == '\n' || c == '\t') c = ' ';
        if (c == ' ' && (space || !o || Out[o - 1] == '\n')) { i++; continue; }
        space = c == ' ';
        if (Map) Map[o] = i;
        Out[o++] = c;
        i++;
    }
    while (o && Out[o - 1] == ' ') o--;
    if (Map) Map[o] = b;
    Out[o] = 0;
    return o;
}

/* ------------------------------------------------------------ Design view: laying the blocks out */
typedef struct { BOOLEAN B, I, U, Link; } STYLE;
static PAPXFONT BlockFont(UCHAR Kind, STYLE st)
{
    const THEMEW *t = &Themes[Theme];
    switch (Kind) {
    case B_H1: return OfcFont(t->HeadFam, 22, TRUE, st.I);
    case B_H2: return OfcFont(t->HeadFam, 16, TRUE, st.I);
    case B_H3: return OfcFont(t->HeadFam, 13, TRUE, st.I);
    case B_PRE: return OfcFont(DF_CODE, 10, st.B, FALSE);
    default: return OfcFont(t->Fam, 11, st.B, st.I);
    }
}
/* draws (or, with s NULL, measures) a block's inline HTML wrapped to Width; the height */
static LONG Flow(PSURFACE s, BLOCK *b, LONG X, LONG Y, LONG Width)
{
    PAGE *p = Cur();
    PCSTR src = p->Code.Text;
    const THEMEW *t = &Themes[Theme];
    STYLE st = { 0 };
    LONG lineH = BlockFont(b->Kind, st)->LineHeight + 4, x = 0, y = 0;
    ULONG baseColor = b->Kind >= B_H1 && b->Kind <= B_H3 ? t->Heading : t->Text;
    /* words, with their style, one at a time; a line is drawn as it fills, for the alignment */
    typedef struct { CHAR W[64]; STYLE S; LONG X, Wd; } WORD_;
    static WORD_ line[200];
    ULONG lw = 0;
    #define FLUSH() do { \
        LONG used = lw ? line[lw - 1].X + line[lw - 1].Wd : 0, off = b->Align == 1 ? (Width - used) / 2 : b->Align == 2 ? Width - used : 0; \
        if (s) for (ULONG q = 0; q < lw; q++) { PAPXFONT f = BlockFont(b->Kind, line[q].S); ULONG c = line[q].S.Link ? t->Link : baseColor; \
            FontDraw(s, f, X + off + line[q].X, Y + y + f->Ascent + 2, line[q].W, c); \
            if (line[q].S.U || line[q].S.Link) GdiFillRect(s, MakeRect(X + off + line[q].X, Y + y + f->Ascent + 4, line[q].Wd, 1), c); } \
        lw = 0; x = 0; y += lineH; } while (0)
    CHAR word[64];
    ULONG wn = 0;
    BOOLEAN gap = FALSE;                /* white space before the next word */
    for (ULONG i = b->Inner; i <= b->InnerEnd; i++) {
        CHAR c = i < b->InnerEnd ? src[i] : ' ';
        BOOLEAN tag = c == '<' && i < b->InnerEnd;
        BOOLEAN br = tag && TagIs(src + i + 1, "br");
        if (c == '&' && i < b->InnerEnd) {
            static const struct { PCSTR E; CHAR R; } e[] = { { "&amp;", '&' }, { "&lt;", '<' }, { "&gt;", '>' }, { "&quot;", '"' }, { "&nbsp;", ' ' }, { "&#39;", '\'' } };
            for (ULONG k = 0; k < ARRAYSIZE(e); k++) { ULONG l = (ULONG)strlen(e[k].E); if (!_strnicmp(src + i, e[k].E, l)) { c = e[k].R; i += l - 1; break; } }
        }
        if (c == ' ' || c == '\n' || c == '\r' || c == '\t' || tag || wn >= 62) {
            if (wn) {
                word[wn] = 0;
                PAPXFONT f = BlockFont(b->Kind, st);
                LONG ww = FontMeasure(f, word), sp = lw && gap ? FontMeasure(f, " ") : 0;
                if (x && x + sp + ww > Width) { FLUSH(); sp = 0; }
                x += sp;
                if (lw < ARRAYSIZE(line)) { strcpy(line[lw].W, word); line[lw].S = st; line[lw].X = x; line[lw].Wd = ww; lw++; }
                x += ww;
                wn = 0;
                gap = FALSE;
            }
            if (c == ' ' || c == '\n' || c == '\r' || c == '\t') gap = TRUE;
            if (tag) {
                ULONG te = TagEnd(src, i, b->InnerEnd);
                PCSTR g = src + i + 1;
                BOOLEAN close = *g == '/';
                if (close) g++;
                if (TagIs(g, "b") || TagIs(g, "strong")) st.B = !close;
                else if (TagIs(g, "i") || TagIs(g, "em")) st.I = !close;
                else if (TagIs(g, "u")) st.U = !close;
                else if (TagIs(g, "a")) st.Link = !close;
                if (br) FLUSH();
                i = te - 1;
            } else if (c != ' ' && c != '\n' && c != '\r' && c != '\t' && wn < 62) word[wn++] = c;
            continue;
        }
        word[wn++] = c;
    }
    if (lw || !y) FLUSH();
    return y;
}
static PAPXIMAGE ImageFor(PCSTR Src, LONG MaxW)
{
    /* the site's pictures, kept as they were last drawn */
    static struct { CHAR Src[200]; PAPXIMAGE Img; LONG W; } cache[16];
    for (int i = 0; i < 16; i++) if (cache[i].Img && !strcmp(cache[i].Src, Src) && cache[i].W == MaxW) return cache[i].Img;
    WCHAR path[300], rel[200];
    OfcToWide(rel, 190, Src, (ULONG)strlen(Src));
    for (PWCHAR q = rel; *q; q++) if (*q == '/') *q = '\\';
    ShJoinPath(path, ARRAYSIZE(path), Site, rel);
    PAPXIMAGE full = ShLoadImageFile(path);
    if (!full) return NULL;
    PAPXIMAGE img = full;
    if (full->Width > MaxW) { img = ImgScale(full, MaxW, full->Height * MaxW / full->Width); ExFreePool(full); if (!img) return NULL; }
    static int next;
    int slot = next++ % 16;
    if (cache[slot].Img) ExFreePool(cache[slot].Img);
    _snprintf(cache[slot].Src, sizeof(cache[slot].Src), "%s", Src);
    cache[slot].Img = img;
    cache[slot].W = MaxW;
    return img;
}
static LONG BlockHeight(BLOCK *b, LONG Width)
{
    switch (b->Kind) {
    case B_HR: return 18;
    case B_IMG: { PAPXIMAGE img = ImageFor(b->Src, Width); return img ? img->Height + 8 : 60; }
    case B_TABLE: {
        ULONG rows = 0;
        PCSTR s = Cur()->Code.Text;
        for (ULONG i = b->Inner; i + 3 < b->InnerEnd; i++) if (!_strnicmp(s + i, "<tr", 3)) rows++;
        return (LONG)MAX(rows, 1u) * 28 + 8;
    }
    default: {
        LONG h = Flow(NULL, b, 0, 0, b->Kind == B_LI ? Width - 24 : Width);
        return h + (b->Kind == B_H1 ? 12 : b->Kind <= B_H3 && b->Kind ? 8 : 8);
    }
    }
}

/* ------------------------------------------------------------ geometry */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static RECT ListRect(VOID) { RECT c = Content(); return (RECT){ c.left, c.top, ShowList ? c.left + LIST_W : c.left, c.bottom }; }
static RECT EditorArea(VOID) { RECT c = Content(), l = ListRect(); return (RECT){ l.right + (ShowList ? 1 : 0), c.top + TABS_H, c.right, c.bottom - VIEWS_H }; }
static RECT CodeRect(VOID)
{
    RECT a = EditorArea();
    PAGE *p = Cur();
    if (!p || p->View == 0) return (RECT){ 0, 0, 0, 0 };
    if (p->View == 2) return a;
    return (RECT){ a.left, a.top, a.right, a.top + (a.bottom - a.top) * 2 / 5 };
}
static RECT DesignRect(VOID)
{
    RECT a = EditorArea();
    PAGE *p = Cur();
    if (!p || p->View == 2) return (RECT){ 0, 0, 0, 0 };
    if (p->View == 1) a.top = CodeRect().bottom + 4;
    return a;
}
static LONG PageW(VOID) { RECT d = DesignRect(); return MIN(820, d.right - d.left - 60); }
static VOID Layout(VOID)
{
    PAGE *p = Cur();
    if (!p) return;
    RECT d = DesignRect();
    LONG w = PageW(), x = d.left + (d.right - d.left - w) / 2, y = d.top + 24 - p->ScrollY;
    for (ULONG i = 0; i < BlockCount; i++) {
        BLOCK *b = &Blocks[i];
        LONG h = (int)i == EditBlock ? MAX(BlockHeight(b, w), OfcTextHeight(&Ed, b->Kind == B_LI ? w - 24 : w) + 8) : BlockHeight(b, w);
        b->R = MakeRect(x, y, w, h);
        y += h + (b->Kind == B_LI ? 0 : 6);
    }
}

/* ------------------------------------------------------------ painting */
static VOID PaintBlocks(PSHWINDOW w, PSURFACE s)
{
    PAGE *p = Cur();
    RECT d = DesignRect(), clip = s->Clip, x;
    if (RectEmpty(&d) || !IntersectRect(&x, &clip, &d)) return;
    GdiSetClip(s, &x);
    const THEMEW *t = &Themes[Theme];
    GdiFillRect(s, d, RGB(200, 205, 212));
    LONG w0 = PageW() + 40, x0 = d.left + (d.right - d.left - w0) / 2;
    GdiFillRect(s, MakeRect(x0, d.top, w0, d.bottom - d.top), t->Back);
    Layout();
    PCSTR src = p->Code.Text ? p->Code.Text : "";
    for (ULONG i = 0; i < BlockCount; i++) {
        BLOCK *b = &Blocks[i];
        if (b->R.bottom < d.top || b->R.top > d.bottom) continue;
        if (w->Hot == EL_BLOCK + (int)i && (int)i != EditBlock) {
            for (LONG q = b->R.left - 4; q < b->R.right + 4; q += 4) { GdiFillRect(s, MakeRect(q, b->R.top - 2, 2, 1), RGB(150, 170, 200)); GdiFillRect(s, MakeRect(q, b->R.bottom + 1, 2, 1), RGB(150, 170, 200)); }
        }
        if ((int)i == EditBlock) {
            GdiRoundFrame(s, InflateRectR(b->R, 3), 0, RGB(229, 195, 101));
            static const PCSTR tags[] = { "p", "h1", "h2", "h3", "li", "hr", "img", "table", "pre" };
            CHAR tg[16];
            _snprintf(tg, sizeof(tg), "<%s>", tags[b->Kind]);
            RECT tr = MakeRect(b->R.left - 3, b->R.top - 19, FontMeasure(Apxw.FontSmall, tg) + 10, 16);
            GdiFillRect(s, tr, RGB(229, 195, 101));
            TxtIn(s, Apxw.FontSmall, tr, tg, RGB(40, 30, 0));
            STYLE st = { 0 };
            Ed.Font = BlockFont(b->Kind, st);
            Ed.Color = b->Kind >= B_H1 && b->Kind <= B_H3 ? t->Heading : t->Text;
            Ed.Align = b->Align;
            RECT er = b->R;
            if (b->Kind == B_LI) { er.left += 24; GdiRoundRect(s, MakeRect(b->R.left + 8, b->R.top + 9, 6, 6), 3, t->Text, t->Text); }
            OfcTextPaint(&Ed, s, er, TRUE, CaretOn);
            continue;
        }
        switch (b->Kind) {
        case B_HR: GdiFillRect(s, MakeRect(b->R.left, b->R.top + 8, b->R.right - b->R.left, 2), t->Accent); break;
        case B_IMG: {
            PAPXIMAGE img = ImageFor(b->Src, b->R.right - b->R.left);
            if (img) GdiDrawImage(s, img, b->R.left + (b->Align == 1 ? (b->R.right - b->R.left - img->Width) / 2 : b->Align == 2 ? b->R.right - b->R.left - img->Width : 0), b->R.top + 4, 255);
            else { GdiRoundFrame(s, MakeRect(b->R.left, b->R.top, 160, 56), 0, RGB(170, 170, 170)); OfcGlyph(s, MakeRect(b->R.left, b->R.top, 30, 56), G_PICTURE, RGB(120, 120, 120)); Txt(s, Apxw.FontSmall, b->R.left + 30, b->R.top + 20, b->Src, RGB(120, 120, 120)); }
            break;
        }
        case B_TABLE: {
            /* the cells, row by row */
            LONG y = b->R.top + 4;
            for (ULONG k = b->Inner; k + 3 < b->InnerEnd; k++) {
                if (_strnicmp(src + k, "<tr", 3)) continue;
                ULONG re = k + 3;
                while (re + 5 < b->InnerEnd && _strnicmp(src + re, "</tr", 4) && _strnicmp(src + re, "<tr", 3)) re++;
                ULONG cells = 0;
                for (ULONG c = k; c + 3 < re; c++) if (!_strnicmp(src + c, "<td", 3) || !_strnicmp(src + c, "<th", 3)) cells++;
                LONG cw = (b->R.right - b->R.left) / (LONG)MAX(cells, 1u), cx = b->R.left;
                for (ULONG c = k; c + 3 < re; c++) {
                    if (_strnicmp(src + c, "<td", 3) && _strnicmp(src + c, "<th", 3)) continue;
                    BOOLEAN th = !_strnicmp(src + c, "<th", 3);
                    ULONG a = TagEnd(src, c, re), e = a;
                    while (e + 4 < re && _strnicmp(src + e, "</td", 4) && _strnicmp(src + e, "</th", 4) && _strnicmp(src + e, "<td", 3)) e++;
                    CHAR cell[200];
                    PlainText(src, a, e, cell, sizeof(cell), NULL);
                    RECT cr = MakeRect(cx, y, cw, 28);
                    if (th) GdiFillRect(s, cr, t->Accent);
                    GdiRoundFrame(s, cr, 0, t->Accent);
                    STYLE st = { th, 0, 0, 0 };
                    TxtIn(s, BlockFont(B_P, st), (RECT){ cr.left + 4, cr.top, cr.right - 2, cr.bottom }, cell[0] ? cell : " ", th ? t->Back : t->Text);
                    cx += cw;
                    c = e;
                }
                y += 28;
                k = re - 1;
            }
            break;
        }
        case B_LI:
            GdiRoundRect(s, MakeRect(b->R.left + 8, b->R.top + 9, 6, 6), 3, t->Text, t->Text);
            Flow(s, b, b->R.left + 24, b->R.top, b->R.right - b->R.left - 24);
            break;
        case B_PRE: GdiFillRect(s, b->R, RGB(244, 244, 244)); Flow(s, b, b->R.left + 6, b->R.top, b->R.right - b->R.left - 12); break;
        default: Flow(s, b, b->R.left, b->R.top, b->R.right - b->R.left); break;
        }
    }
    if (!BlockCount) Txt(s, BlockFont(B_P, (STYLE){ 0 }), x0 + 20, d.top + 24, "Click here and type to start the page.", RGB(150, 150, 150));
    GdiSetClip(s, &clip);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, cc = OfcContentRect(&Bar, c);
    if (IntersectRect(&x, &clip, &cc)) {
        GdiSetClip(s, &x);
        /* the Folder List */
        if (ShowList) {
            RECT l = ListRect();
            GdiFillRect(s, l, RGB(255, 255, 255));
            GdiFillRect(s, MakeRect(l.right, l.top, 1, l.bottom - l.top), RGB(160, 168, 180));
            RECT h = MakeRect(l.left, l.top, LIST_W, 26);
            GdiGradientRect(s, h, RGB(232, 240, 228), RGB(210, 226, 202));
            TxtIn(s, Apxw.FontUiBold, h, "Folder List", RGB(40, 80, 30));
            LONG y = l.top + 30;
            if (Site[0]) {
                OfcGlyph(s, MakeRect(l.left + 4, y, 18, 22), G_WEB, RGB(40, 100, 30));
                TxtIn(s, Apxw.FontUiBold, MakeRect(l.left + 22, y, LIST_W - 26, 22), SiteName, RGB(20, 20, 20));
                y += 24;
                for (ULONG i = 0; i < FileCount; i++) {
                    RECT r = MakeRect(l.left + 4, y, LIST_W - 8, 22);
                    if ((int)i == SelFile) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
                    else if (w->Hot == EL_FILE + (int)i) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
                    LONG ind = Files[i].Child ? 32 : 16;
                    PCWSTR leaf = ShLeafName(Files[i].Name);
                    BOOLEAN html = OfcHasExt(leaf, L".html") || OfcHasExt(leaf, L".htm");
                    OfcGlyph(s, MakeRect(r.left + ind - 4, r.top, 18, 22), Files[i].Folder ? G_FOLDER : html ? G_PAGE : OfcHasExt(leaf, L".css") ? G_CODE : G_PICTURE,
                             Files[i].Folder ? RGB(200, 160, 40) : RGB(70, 90, 120));
                    CHAR nm[120];
                    ShUtf16ToUtf8(nm, sizeof(nm), leaf, (ULONG)wcslen(leaf));
                    TxtIn(s, OfcFont(DF_BODY, 10, FALSE, FALSE), (RECT){ r.left + ind + 14, r.top, r.right, r.bottom }, nm, RGB(20, 20, 20));
                    y += 22;
                }
            } else Txt(s, Apxw.FontSmall, l.left + 10, y + 4, "No site open: File > New or Open.", RGB(110, 116, 126));
        }
        /* the page tabs */
        RECT a = EditorArea();
        RECT tr = MakeRect(a.left, a.top - TABS_H, a.right - a.left, TABS_H);
        GdiFillRect(s, tr, RGB(222, 230, 218));
        GdiFillRect(s, MakeRect(tr.left, tr.bottom - 1, tr.right - tr.left, 1), RGB(150, 166, 140));
        LONG tx = tr.left + 4;
        for (ULONG i = 0; i < TabCount; i++) {
            CHAR nm[110];
            _snprintf(nm, sizeof(nm), "%s%s", Tabs_[i]->Name, Tabs_[i]->Modified ? "*" : "");
            LONG tw = MIN(180, FontMeasure(Apxw.FontUi, nm) + 40);
            RECT t = MakeRect(tx, tr.top + 3, tw, TABS_H - 3);
            BOOLEAN cur = (int)i == CurTab;
            GdiGradientRect(s, t, cur ? RGB(255, 255, 255) : w->Hot == EL_TAB + (int)i ? RGB(255, 245, 210) : RGB(240, 245, 237), cur ? RGB(255, 255, 255) : RGB(226, 234, 222));
            GdiRoundFrame(s, t, 0, RGB(150, 166, 140));
            if (cur) GdiFillRect(s, MakeRect(t.left + 1, t.bottom - 1, tw - 2, 1), RGB(255, 255, 255));
            TxtIn(s, Apxw.FontUi, (RECT){ t.left + 4, t.top, t.right - 18, t.bottom }, nm, RGB(20, 20, 20));
            ULONG ink = w->Hot == EL_TABX + (int)i ? RGB(200, 40, 30) : RGB(120, 128, 140);
            for (int q = 0; q < 7; q++) { GdiFillRect(s, MakeRect(t.right - 14 + q, t.top + 7 + q, 2, 1), ink); GdiFillRect(s, MakeRect(t.right - 8 - q, t.top + 7 + q, 2, 1), ink); }
            tx += tw + 2;
        }
        PAGE *p = Cur();
        if (!p) {
            GdiFillRect(s, a, RGB(200, 205, 212));
            TxtIn(s, Apxw.FontUi, MakeRect(a.left, a.top + 40, a.right - a.left, 24), Site[0] ? "Double-click a page in the Folder List to open it." : "Make a site with File > New, or open one with File > Open.", RGB(80, 86, 96));
        } else {
            RECT cr = CodeRect();
            if (!RectEmpty(&cr)) {
                GdiFillRect(s, cr, RGB(255, 255, 255));
                p->Code.Font = OfcFont(DF_CODE, 10, FALSE, FALSE);
                p->Code.Color = RGB(0, 0, 128);
                /* line numbers */
                GdiFillRect(s, MakeRect(cr.left, cr.top, 40, cr.bottom - cr.top), RGB(244, 246, 242));
                LONG lh = p->Code.LineH ? p->Code.LineH : 16, first = p->Code.ScrollY / MAX(lh, 1);
                OfcTextPaint(&p->Code, s, (RECT){ cr.left + 46, cr.top + 2, cr.right - 4, cr.bottom - 2 }, Focus == 1, CaretOn);
                ULONG line = 1, k = 0;
                for (ULONG i = 0; i < p->Code.LineCount; i++) {
                    if (i == 0 || (p->Code.Lines[i].Start > 0 && p->Code.Text[p->Code.Lines[i].Start - 1] == '\n')) {
                        line = 1;
                        for (k = 0; k < p->Code.Lines[i].Start; k++) if (p->Code.Text[k] == '\n') line++;
                        LONG ly = cr.top + 2 + (LONG)i * lh - (LONG)first * lh - (p->Code.ScrollY % MAX(lh, 1));
                        if (ly > cr.bottom) break;
                        if (ly >= cr.top - lh) { CHAR ln[12]; _snprintf(ln, sizeof(ln), "%lu", line); Txt(s, Apxw.FontSmall, cr.left + 34 - FontMeasure(Apxw.FontSmall, ln), ly + 2, ln, RGB(140, 150, 130)); }
                    }
                }
                if (p->View == 1) GdiFillRect(s, MakeRect(cr.left, cr.bottom, cr.right - cr.left, 4), RGB(200, 212, 196));
            }
            PaintBlocks(w, s);
        }
        /* the view buttons at the bottom */
        RECT vb = MakeRect(a.left, a.bottom, a.right - a.left, VIEWS_H);
        GdiGradientRect(s, vb, RGB(236, 242, 233), RGB(218, 228, 212));
        static const PCSTR views[3] = { "Design", "Split", "Code" };
        static const UCHAR vg[3] = { G_LAYOUT, G_SPLIT, G_CODE };
        for (int i = 0; i < 3; i++) {
            RECT r = MakeRect(vb.left + 6 + i * 84, vb.top + 3, 80, VIEWS_H - 6);
            if (p && p->View == i) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == EL_VIEW + i) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(r.left + 2, r.top, 20, r.bottom - r.top), vg[i], RGB(50, 90, 40));
            TxtIn(s, Apxw.FontUi, (RECT){ r.left + 20, r.top, r.right, r.bottom }, views[i], RGB(20, 20, 20));
        }
        GdiSetClip(s, &clip);
    }
    CHAR left[260], right[120];
    PAGE *p = Cur();
    if (Status[0]) _snprintf(left, sizeof(left), "%s", Status);
    else if (p && EditBlock >= 0) _snprintf(left, sizeof(left), "Editing <%s> in %s", (PCSTR[]){ "p", "h1", "h2", "h3", "li", "hr", "img", "table", "pre" }[Blocks[EditBlock].Kind], p->Name);
    else _snprintf(left, sizeof(left), "%s", p ? p->Name : "");
    _snprintf(right, sizeof(right), "%s%s", PageTitle[0] && p ? "Title: " : "", p ? PageTitle : "");
    OfcPaintChrome(w, s, c, &Bar, left, right);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ editing the source */
static VOID SourceChanged(PAGE *p) { p->Modified = TRUE; Parse(); }
static VOID Replace(PAGE *p, ULONG a, ULONG b, PCSTR With, ULONG Len)
{
    p->Code.Caret = a;
    p->Code.Anchor = b;
    OfcTextInsert(&p->Code, With, Len);
    SourceChanged(p);
}
static VOID EndEdit(VOID);
static VOID BeginEdit(int i, LONG x, LONG y)
{
    PAGE *p = Cur();
    if (!p || i < 0 || (ULONG)i >= BlockCount) return;
    BLOCK *b = &Blocks[i];
    if (b->Kind == B_HR || b->Kind == B_IMG || b->Kind == B_TABLE) { EndEdit(); EditBlock = -1; _snprintf(Status, sizeof(Status), "Change pictures, lines and tables in Code view."); return; }
    EditBlock = i;
    CHAR *t = ExAllocatePoolWithTag(NonPagedPool, 8192, 'gpPA');
    if (!t) return;
    ULONG n = PlainText(p->Code.Text, b->Inner, b->InnerEnd, t, 8192, NULL);
    OfcTextSet(&Ed, t, n);
    if (EdOriginal) ExFreePool(EdOriginal);
    EdOriginal = OfcStrDupN(t, n);
    ExFreePool(t);
    Ed.Caret = Ed.Anchor = Ed.Len;
    Layout();
    if (x >= 0) { RECT er = b->R; if (b->Kind == B_LI) er.left += 24; OfcTextClick(&Ed, er, x, y, FALSE, FALSE); }
    Focus = 0;
    CaretOn = TRUE; CaretAt = ShTicks();
}
/* the edited text goes back into the source (only if it changed, so formatting stays) */
static VOID EndEdit(VOID)
{
    PAGE *p = Cur();
    if (!p || EditBlock < 0 || (ULONG)EditBlock >= BlockCount) { EditBlock = -1; return; }
    BLOCK *b = &Blocks[EditBlock];
    PCHAR now = OfcStrDupN(Ed.Text ? Ed.Text : "", Ed.Len);
    if (now && EdOriginal && strcmp(now, EdOriginal)) {
        OFC_BUF h = { 0 };
        EscapeHtml(&h, now, (ULONG)strlen(now));
        Replace(p, b->Inner, b->InnerEnd, h.Data ? h.Data : "", h.Len);
        OfcBufFree(&h);
    }
    if (now) ExFreePool(now);
    EditBlock = -1;
}
/* Enter: the rest of the paragraph becomes a new one after it */
static VOID SplitBlock(VOID)
{
    PAGE *p = Cur();
    if (!p || EditBlock < 0) return;
    int i = EditBlock;
    UCHAR kind = Blocks[i].Kind;
    PCHAR rest = OfcStrDupN(Ed.Text + Ed.Caret, Ed.Len - Ed.Caret);
    Ed.Anchor = Ed.Len;
    OfcTextInsert(&Ed, "", 0);
    EndEdit();
    BLOCK *b = &Blocks[i];
    OFC_BUF h = { 0 };
    PCSTR tag = kind == B_LI ? "li" : "p";       /* a heading's next line is a paragraph */
    OfcPrintf(&h, "\r\n<%s>", tag);
    if (rest) EscapeHtml(&h, rest, (ULONG)strlen(rest));
    OfcPrintf(&h, "</%s>", tag);
    ULONG at = b->OuterEnd;
    Replace(p, at, at, h.Data, h.Len);
    OfcBufFree(&h);
    if (rest) ExFreePool(rest);
    /* the new one is the block that starts there */
    for (ULONG k = 0; k < BlockCount; k++) if (Blocks[k].Outer >= at + 2 && Blocks[k].Outer <= at + 2) { BeginEdit((int)k, -1, -1); Ed.Caret = Ed.Anchor = 0; return; }
    for (ULONG k = 0; k < BlockCount; k++) if (Blocks[k].Outer > at) { BeginEdit((int)k, -1, -1); Ed.Caret = Ed.Anchor = 0; return; }
}
/* wraps the selection being edited in <Tag> (or an <a href>) */
static VOID Wrap(PCSTR Open, PCSTR Close)
{
    PAGE *p = Cur();
    if (!p || EditBlock < 0) { _snprintf(Status, sizeof(Status), "Click into the page, and pick some text first."); return; }
    ULONG a = MIN(Ed.Caret, Ed.Anchor), z = MAX(Ed.Caret, Ed.Anchor);
    if (a == z) { _snprintf(Status, sizeof(Status), "Pick the text to change first."); return; }
    int i = EditBlock;
    EndEdit();
    BLOCK *b = &Blocks[i];
    static ULONG map[8200];
    CHAR *t = ExAllocatePoolWithTag(NonPagedPool, 8192, 'gpPA');
    if (!t) return;
    ULONG n = PlainText(p->Code.Text, b->Inner, b->InnerEnd, t, 8192, map);
    ExFreePool(t);
    if (z > n) z = n;
    ULONG ha = map[a], hz = z < n ? map[z] : b->InnerEnd;
    if (z == n) hz = b->InnerEnd;
    /* the closing tag first, so the opening one's place doesn't move */
    Replace(p, hz, hz, Close, (ULONG)strlen(Close));
    Replace(p, ha, ha, Open, (ULONG)strlen(Open));
    BeginEdit(i, -1, -1);
    Ed.Anchor = a; Ed.Caret = z;
}
static VOID SetKind(UCHAR Kind)
{
    PAGE *p = Cur();
    if (!p || EditBlock < 0) return;
    int i = EditBlock;
    EndEdit();
    BLOCK *b = &Blocks[i];
    if (b->Kind == Kind) { BeginEdit(i, -1, -1); return; }
    static const PCSTR tags[] = { "p", "h1", "h2", "h3", "li" };
    CHAR *inner = OfcStrDupN(p->Code.Text + b->Inner, b->InnerEnd - b->Inner);
    if (!inner) return;
    OFC_BUF h = { 0 };
    CHAR st[48] = "";
    if (b->Align) _snprintf(st, sizeof(st), " style=\"text-align:%s\"", b->Align == 1 ? "center" : "right");
    if (Kind == B_LI) OfcPrintf(&h, "<ul><li%s>%s</li></ul>", st, inner);
    else OfcPrintf(&h, "<%s%s>%s</%s>", tags[Kind], st, inner, tags[Kind]);
    ULONG at = b->Outer;
    Replace(p, b->Outer, b->OuterEnd, h.Data, h.Len);
    OfcBufFree(&h);
    ExFreePool(inner);
    for (ULONG k = 0; k < BlockCount; k++) if (Blocks[k].Outer >= at && Blocks[k].Kind == Kind) { BeginEdit((int)k, -1, -1); return; }
}
static VOID SetAlign(UCHAR Align)
{
    PAGE *p = Cur();
    if (!p || EditBlock < 0) return;
    int i = EditBlock;
    EndEdit();
    BLOCK *b = &Blocks[i];
    if (b->Outer == b->Inner) return;                       /* loose text has no tag to align */
    static const PCSTR tags[] = { "p", "h1", "h2", "h3", "li", "hr", "p", "table", "pre" };
    CHAR open[80];
    if (Align) _snprintf(open, sizeof(open), "<%s style=\"text-align:%s\">", tags[b->Kind], Align == 1 ? "center" : "right");
    else _snprintf(open, sizeof(open), "<%s>", tags[b->Kind]);
    Replace(p, b->Outer, b->Inner, open, (ULONG)strlen(open));
    BeginEdit(i, -1, -1);
}
/* something new after the block being edited (or at the end of the body) */
static VOID InsertHtml(PCSTR Html)
{
    PAGE *p = Cur();
    if (!p) return;
    ULONG at;
    if (p->View == 2 || (Focus == 1 && p->View == 1)) { OfcTextInsert(&p->Code, Html, (ULONG)strlen(Html)); SourceChanged(p); return; }
    if (EditBlock >= 0) { int i = EditBlock; EndEdit(); at = Blocks[i].OuterEnd; }
    else {
        at = p->Code.Len;
        for (ULONG k = 0; k + 7 <= p->Code.Len; k++) if (!_strnicmp(p->Code.Text + k, "</body>", 7)) { at = k; break; }
    }
    OFC_BUF h = { 0 };
    OfcPrintf(&h, "\r\n%s", Html);
    Replace(p, at, at, h.Data, h.Len);
    OfcBufFree(&h);
}

/* ------------------------------------------------------------ pages and sites */
static BOOLEAN SavePage(PAGE *p)
{
    if (!p) return FALSE;
    if (EditBlock >= 0 && p == Cur()) { int i = EditBlock; EndEdit(); BeginEdit(i, -1, -1); }
    NTSTATUS st = IoWriteWholeFile(p->Path, p->Code.Text ? p->Code.Text : "", p->Code.Len);
    if (!NT_SUCCESS(st)) { CHAR m[200]; _snprintf(m, sizeof(m), "%s couldn't be saved (0x%08lX).", p->Name, st); ShErrorBox(&Win, "Apex Pages", m); return FALSE; }
    p->Modified = FALSE;
    _snprintf(Status, sizeof(Status), "Saved %s", p->Name);
    return TRUE;
}
static VOID UpdateTitle(VOID)
{
    static CHAR t[200];
    PAGE *p = Cur();
    if (!Site[0]) _snprintf(t, sizeof(t), "Apex Pages");
    else _snprintf(t, sizeof(t), "%s%s%s - Apex Pages", SiteName, p ? " - " : "", p ? p->Name : "");
    Win.Title = t;
}
static VOID OpenPage(PCWSTR Path)
{
    EndEdit();
    for (ULONG i = 0; i < TabCount; i++) if (!_wcsicmp(Tabs_[i]->Path, Path)) { CurTab = (int)i; Parse(); UpdateTitle(); return; }
    if (TabCount >= MAX_TABS) { ShErrorBox(&Win, "Apex Pages", "Close a page first: Apex Pages keeps eight open at once."); return; }
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, &d, &n))) { ShErrorBox(&Win, "Apex Pages", "That page couldn't be read."); return; }
    PAGE *p = OfcAlloc(sizeof(PAGE));
    if (!p) { ExFreePool(d); return; }
    wcsncpy(p->Path, Path, 299);
    OfcLeafUtf8(Path, p->Name, sizeof(p->Name));
    OfcTextInit(&p->Code, NULL);
    /* CRLF stays as it is; tabs show as spaces in the editor */
    OfcTextSet(&p->Code, d, n);
    ExFreePool(d);
    Tabs_[TabCount] = p;
    CurTab = (int)TabCount++;
    Parse();
    UpdateTitle();
}
static VOID AskCloseDone(int Choice);
static int Closing = -1;
static VOID ClosePage(int i)
{
    if (i < 0 || (ULONG)i >= TabCount) return;
    if (i == CurTab) EndEdit();
    if (Tabs_[i]->Modified) { Closing = i; OfcAskSave(&Win, "Apex Pages", Tabs_[i]->Name, AskCloseDone); return; }
    OfcTextFree(&Tabs_[i]->Code);
    ExFreePool(Tabs_[i]);
    memmove(&Tabs_[i], &Tabs_[i + 1], sizeof(PVOID) * (TabCount - i - 1));
    TabCount--;
    CurTab = TabCount ? (int)MIN((ULONG)MAX(i, 0), TabCount - 1) : -1;
    Parse();
    UpdateTitle();
    ShInvalidateWindow(&Win);
}
static VOID AskCloseDone(int Choice)
{
    int i = Closing;
    Closing = -1;
    if (Choice == 2 || i < 0) return;
    if (Choice == 0 && !SavePage(Tabs_[i])) return;
    Tabs_[i]->Modified = FALSE;
    ClosePage(i);
}
static VOID PageHtml(OFC_BUF *b, PCSTR Title, PCSTR Body)
{
    OfcPrintf(b, "<!DOCTYPE html>\r\n<html>\r\n<head>\r\n<meta charset=\"utf-8\">\r\n<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\r\n<title>%s</title>\r\n"
                 "<link rel=\"stylesheet\" href=\"style.css\">\r\n</head>\r\n<body>\r\n%s\r\n</body>\r\n</html>\r\n", Title, Body);
}
static VOID WritePage(PCWSTR Name, PCSTR Title, PCSTR Body)
{
    OFC_BUF b = { 0 };
    PageHtml(&b, Title, Body);
    WCHAR p[300];
    ShJoinPath(p, ARRAYSIZE(p), Site, Name);
    if (b.Data) IoWriteWholeFile(p, b.Data, b.Len);
    OfcBufFree(&b);
}
static VOID OpenSite(PCWSTR Folder)
{
    while (TabCount) { Tabs_[TabCount - 1]->Modified = FALSE; ClosePage((int)TabCount - 1); }
    wcsncpy(Site, Folder, 259);
    OfcLeafUtf8(Folder, SiteName, sizeof(SiteName));
    Theme = 0;
    WCHAR ini[300];
    SiteIni(ini);
    OFC_LINES L;
    if (OfcLinesOpen(&L, ini)) { PCHAR line; while ((line = OfcNextLine(&L)) != NULL) if (!strncmp(line, "theme=", 6)) Theme = CLAMP(line[6] - '0', 0, (int)ARRAYSIZE(Themes) - 1); OfcLinesClose(&L); }
    LoadFiles();
    SelFile = -1;
    WCHAR idx[300];
    ShJoinPath(idx, ARRAYSIZE(idx), Site, L"index.html");
    PVOID d; ULONG n;
    if (NT_SUCCESS(IoReadWholeFile(idx, &d, &n))) { ExFreePool(d); OpenPage(idx); }
    OfcAddRecent(&Bar, Folder);
    UpdateTitle();
}
static VOID MakeSite(PCSTR Name, LONG T)
{
    WCHAR root[260], f[260], w[90];
    if (!OfcDataFolder(L"My Web Sites", root, ARRAYSIZE(root))) { ShErrorBox(&Win, "Apex Pages", "Web sites need a disk to be kept on."); return; }
    OfcToWide(w, 80, Name, (ULONG)strlen(Name));
    for (PWCHAR p = w; *p; p++) if (wcschr(L"\\/:*?\"<>|", *p)) *p = '_';
    ShJoinPath(f, ARRAYSIZE(f), root, w);
    OfcMakeFolder(f);
    wcscpy(Site, f);
    WCHAR img[300];
    ShJoinPath(img, ARRAYSIZE(img), f, L"images");
    OfcMakeFolder(img);
    Theme = T == 1 ? 1 : T == 2 ? 0 : T == 3 ? 4 : T == 4 ? 2 : 0;
    SaveSiteIni();
    WriteCss();
    CHAR nav[400];
    switch (T) {
    case 1:
        strcpy(nav, "<ul class=\"nav\"><li><a href=\"index.html\">Home</a></li><li><a href=\"about.html\">About Me</a></li><li><a href=\"favorites.html\">Favorites</a></li></ul>");
        { CHAR b[1200]; _snprintf(b, sizeof(b), "%s\r\n<h1>Welcome to my web site</h1>\r\n<p>This is my corner of the web. Here you'll find out a little <b>about me</b>, my interests, and the sites I like.</p>\r\n<h2>What's new</h2>\r\n<ul><li>I made this site with Apex Pages.</li><li>More photos coming soon.</li></ul>\r\n<hr>\r\n<p>Thanks for visiting!</p>", nav); WritePage(L"index.html", "Home", b); }
        { CHAR b[900]; _snprintf(b, sizeof(b), "%s\r\n<h1>About Me</h1>\r\n<p>Write a few lines about yourself: where you're from, what you do, what you love.</p>", nav); WritePage(L"about.html", "About Me", b); }
        { CHAR b[900]; _snprintf(b, sizeof(b), "%s\r\n<h1>Favorites</h1>\r\n<ul><li><a href=\"https://www.wikipedia.org\">Wikipedia</a></li><li><a href=\"https://www.example.com\">Example</a></li></ul>", nav); WritePage(L"favorites.html", "Favorites", b); }
        break;
    case 2:
        strcpy(nav, "<ul class=\"nav\"><li><a href=\"index.html\">Home</a></li><li><a href=\"services.html\">Services</a></li><li><a href=\"contact.html\">Contact Us</a></li></ul>");
        { CHAR b[1400]; _snprintf(b, sizeof(b), "%s\r\n<h1>Your Business Name</h1>\r\n<p><i>Quality you can count on, since 2010.</i></p>\r\n<p>Tell your visitors what you do and why they should choose you. Keep it short and friendly.</p>\r\n<h2>Why choose us</h2>\r\n<ul><li>Friendly, local service</li><li>Fair prices</li><li>Open six days a week</li></ul>\r\n<table>\r\n<tr><th>Day</th><th>Hours</th></tr>\r\n<tr><td>Monday to Friday</td><td>9 a.m. to 6 p.m.</td></tr>\r\n<tr><td>Saturday</td><td>10 a.m. to 4 p.m.</td></tr>\r\n</table>", nav); WritePage(L"index.html", "Home", b); }
        { CHAR b[900]; _snprintf(b, sizeof(b), "%s\r\n<h1>Services</h1>\r\n<h2>Service one</h2>\r\n<p>Describe it here.</p>\r\n<h2>Service two</h2>\r\n<p>Describe it here.</p>", nav); WritePage(L"services.html", "Services", b); }
        { CHAR b[900]; _snprintf(b, sizeof(b), "%s\r\n<h1>Contact Us</h1>\r\n<p>123 Main Street, Your Town<br>Phone: (555) 555-0100<br>E-mail: <a href=\"mailto:info@example.com\">info@example.com</a></p>", nav); WritePage(L"contact.html", "Contact Us", b); }
        break;
    case 3:
        WritePage(L"index.html", "Photo Gallery", "<h1>Photo Gallery</h1>\r\n<p>Put your pictures here: click Picture on the Insert tab. They're copied into the images folder.</p>\r\n<hr>\r\n<h2>Album one</h2>\r\n<p>Pictures from the summer.</p>");
        break;
    case 4:
        WritePage(L"index.html", "My Page", "<h1 style=\"text-align:center\">One Page Is All It Takes</h1>\r\n<p style=\"text-align:center\">A simple site with everything on one page.</p>\r\n<hr>\r\n<h2>About</h2>\r\n<p>Say what this is about.</p>\r\n<h2>Contact</h2>\r\n<p>How to reach you.</p>");
        break;
    default:
        WritePage(L"index.html", "Home", "<h1>Home</h1>\r\n<p>Start typing here.</p>");
        break;
    }
    OpenSite(f);
}
static LONG NewKind;
static VOID SiteNameDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked) { UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked); if (Text && *Text) MakeSite(Text, NewKind); ShInvalidateWindow(&Win); }
static VOID PageNameDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text || !Site[0]) return;
    CHAR file[96], title[96];
    _snprintf(title, sizeof(title), "%s", Text);
    ULONG o = 0;
    for (PCSTR p = Text; *p && o < 80; p++) file[o++] = (CHAR)(isalpha_(*p) || isdigit_(*p) ? tolower_(*p) : '-');
    file[o] = 0;
    strcat(file, ".html");
    WCHAR wf[100], path[300];
    OfcToWide(wf, 96, file, (ULONG)strlen(file));
    ShJoinPath(path, ARRAYSIZE(path), Site, wf);
    PVOID d; ULONG n;
    if (NT_SUCCESS(IoReadWholeFile(path, &d, &n))) { ExFreePool(d); ShErrorBox(&Win, "Apex Pages", "There's already a page with that name."); return; }
    CHAR body[300];
    _snprintf(body, sizeof(body), "<h1>%s</h1>\r\n<p>Start typing here.</p>", title);
    WritePage(wf, title, body);
    LoadFiles();
    OpenPage(path);
    ShInvalidateWindow(&Win);
}
static ULONG CopyTree(PCWSTR From, PCWSTR To);
typedef struct { PCWSTR From, To; ULONG Count; } CPCTX;
static VOID EachCopy(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    CPCTX *c = Ctx;
    if (Name[0] == '.') return;
    WCHAR a[300], b[300];
    ShJoinPath(a, ARRAYSIZE(a), c->From, Name);
    ShJoinPath(b, ARRAYSIZE(b), c->To, Name);
    if (Folder) { OfcMakeFolder(b); c->Count += CopyTree(a, b); }
    else if (NT_SUCCESS(OfcCopyFile(a, b))) c->Count++;
}
static ULONG CopyTree(PCWSTR From, PCWSTR To) { CPCTX c = { From, To, 0 }; OfcListFolder(From, EachCopy, &c); return c.Count; }
static VOID PublishDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text) return;
    for (ULONG i = 0; i < TabCount; i++) if (Tabs_[i]->Modified) SavePage(Tabs_[i]);
    WCHAR to[260];
    OfcToWide(to, 260, Text, (ULONG)strlen(Text));
    /* the folder, and the ones on the way to it */
    for (PWCHAR q = to + 3; *q; q++) if (*q == '\\') { *q = 0; OfcMakeFolder(to); *q = '\\'; }
    if (!OfcMakeFolder(to)) { ShErrorBox(&Win, "Apex Pages", "The site couldn't be published there: the folder can't be made."); return; }
    ULONG n = CopyTree(Site, to);
    _snprintf(Status, sizeof(Status), "Published %lu files to %s.", n, Text);
    ShFilesChanged();
    ShInvalidateWindow(&Win);
}
static VOID LinkDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text) return;
    CHAR open[300];
    _snprintf(open, sizeof(open), "<a href=\"%s\">", Text);
    Wrap(open, "</a>");
    ShInvalidateWindow(&Win);
}
static VOID TitleDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    PAGE *p = Cur();
    if (!Text || !p) return;
    EndEdit();
    for (ULONG k = 0; k + 7 <= p->Code.Len; k++) if (!_strnicmp(p->Code.Text + k, "<title>", 7)) {
        ULONG a = k + 7, b = a;
        while (b + 8 <= p->Code.Len && _strnicmp(p->Code.Text + b, "</title>", 8)) b++;
        Replace(p, a, b, Text, (ULONG)strlen(Text));
        return;
    }
    CHAR t[200];
    _snprintf(t, sizeof(t), "<title>%s</title>\r\n", Text);
    Replace(p, 0, 0, t, (ULONG)strlen(t));
}
static VOID PictureDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File || !Cur()) return;
    WCHAR img[300], to[300];
    ShJoinPath(img, ARRAYSIZE(img), Site, L"images");
    OfcMakeFolder(img);
    ShJoinPath(to, ARRAYSIZE(to), img, ShLeafName(File));
    if (!NT_SUCCESS(OfcCopyFile(File, to))) { ShErrorBox(&Win, "Apex Pages", "The picture couldn't be copied into the site."); return; }
    CHAR leaf[120], h[300];
    OfcLeafUtf8(File, leaf, sizeof(leaf));
    _snprintf(h, sizeof(h), "<p><img src=\"images/%s\" alt=\"%s\"></p>", leaf, leaf);
    InsertHtml(h);
    LoadFiles();
    ShInvalidateWindow(&Win);
}
static VOID OpenSiteDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    WCHAR f[300];
    wcsncpy(f, File, 299);
    PWCHAR sl = wcsrchr(f, '\\');
    if (!sl) return;
    *sl = 0;
    OpenSite(f);
    /* the page that was picked */
    if (OfcHasExt(File, L".html") || OfcHasExt(File, L".htm")) OpenPage(File);
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ commands */
static VOID Execute(OFC_COMMAND *c)
{
    PAGE *p = Cur();
    RECT r = c->Anchor;
    Status[0] = 0;
    switch (c->Kind) {
    case OFC_CMD_NEW: NewKind = c->Index; ShInputBox(&Win, "New Web Site", "Name the web site:", c->Index == 2 ? "My Business" : c->Index == 1 ? "My Site" : "New Site", "Create", NULL, FALSE, SiteNameDone, NULL); return;
    case OFC_CMD_OPEN: { WCHAR f[260]; OfcDataFolder(L"My Web Sites", f, ARRAYSIZE(f)); ShFileDialogEx(&Win, FALSE, "Open Site", f, NULL, L".html", "A page of the site (its folder is opened)", OpenSiteDone, NULL); return; }
    case OFC_CMD_RECENT: OpenSite(c->Path); ShInvalidateWindow(&Win); return;
    case OFC_CMD_SAVE: SavePage(p); ShInvalidateWindow(&Win); return;
    case OFC_CMD_CLOSE: ClosePage(CurTab); return;
    case OFC_CMD_EXIT: ShRequestClose(&Win); return;
    case OFC_CMD_ITEM: break;
    default: return;
    }
    switch (c->Id) {
    case ID_SAVE: SavePage(p); break;
    case ID_PASTE: { ULONG n; PCSTR t = ShGetClipboardText(&n); if (!t || !p) break; if (EditBlock >= 0) OfcTextInsert(&Ed, t, n); else if (Focus == 1) { OfcTextInsert(&p->Code, t, n); SourceChanged(p); } break; }
    case ID_COPY: case ID_CUT:
        if (EditBlock >= 0) { OfcTextCopy(&Ed); if (c->Id == ID_CUT) OfcTextInsert(&Ed, "", 0); }
        else if (p && Focus == 1) { OfcTextCopy(&p->Code); if (c->Id == ID_CUT) { OfcTextInsert(&p->Code, "", 0); SourceChanged(p); } }
        break;
    case ID_BOLD: Wrap("<b>", "</b>"); break;
    case ID_ITALIC: Wrap("<i>", "</i>"); break;
    case ID_UNDERLINE: Wrap("<u>", "</u>"); break;
    case ID_STYLE: { static PCSTR const m[] = { "Paragraph <p>", "Heading 1 <h1>", "Heading 2 <h2>", "Heading 3 <h3>", "Bulleted list <li>" }; OfcMenu(&Win, r.left, r.bottom, m, 5, M_STYLE, EditBlock >= 0 ? MIN(Blocks[EditBlock].Kind, 4) : -1); break; }
    case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: SetAlign((UCHAR)(c->Id - ID_ALEFT)); break;
    case ID_BULLETS: SetKind(EditBlock >= 0 && Blocks[EditBlock].Kind == B_LI ? B_P : B_LI); break;
    case ID_NEWPAGE: if (Site[0]) ShInputBox(&Win, "New Page", "The page's title:", "New Page", "Create", NULL, FALSE, PageNameDone, NULL); break;
    case ID_LINK: {
        if (EditBlock < 0 || Ed.Caret == Ed.Anchor) { _snprintf(Status, sizeof(Status), "Pick the text to link first."); break; }
        ShInputBox(&Win, "Insert Hyperlink", "Link to (a page of the site like about.html, or a web address):", "https://", "OK", NULL, FALSE, LinkDone, NULL);
        break;
    }
    case ID_LINKBAR: {
        OFC_BUF h = { 0 };
        OfcPuts(&h, "<ul class=\"nav\">");
        for (ULONG i = 0; i < FileCount; i++) {
            if (Files[i].Folder || Files[i].Child || !(OfcHasExt(Files[i].Name, L".html") || OfcHasExt(Files[i].Name, L".htm"))) continue;
            CHAR n[120], label[120];
            ShUtf16ToUtf8(n, sizeof(n), Files[i].Name, (ULONG)wcslen(Files[i].Name));
            _snprintf(label, sizeof(label), "%s", !OfcStrICmp(n, "index.html") ? "Home" : n);
            PCHAR dot = strrchr(label, '.');
            if (dot && OfcStrICmp(n, "index.html")) *dot = 0;
            if (label[0]) label[0] = (CHAR)toupper_(label[0]);
            OfcPrintf(&h, "<li><a href=\"%s\">%s</a></li>", n, label);
        }
        OfcPuts(&h, "</ul>");
        OfcPut(&h, "", 1);
        if (h.Data) InsertHtml(h.Data);
        OfcBufFree(&h);
        break;
    }
    case ID_PICTURE: { WCHAR f[260]; if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) wcscpy(f, L"\\SystemRoot\\MEDIA\\PICTURES"); ShFileDialogEx(&Win, FALSE, "Picture", f, NULL, NULL, "PNG, JPEG, GIF or BMP pictures", PictureDone, NULL); break; }
    case ID_TABLE: InsertHtml("<table>\r\n<tr><th>Heading</th><th>Heading</th><th>Heading</th></tr>\r\n<tr><td>&nbsp;</td><td>&nbsp;</td><td>&nbsp;</td></tr>\r\n<tr><td>&nbsp;</td><td>&nbsp;</td><td>&nbsp;</td></tr>\r\n</table>"); break;
    case ID_HR: InsertHtml("<hr>"); break;
    case ID_DATE: { CHAR d[80]; OfcDateLong(OfcToday(), d, sizeof(d)); if (EditBlock >= 0) OfcTextInsert(&Ed, d, (ULONG)strlen(d)); else { CHAR h[120]; _snprintf(h, sizeof(h), "<p>%s</p>", d); InsertHtml(h); } break; }
    case ID_THEME: { static PCSTR names[8]; for (ULONG i = 0; i < ARRAYSIZE(Themes); i++) names[i] = Themes[i].Name; OfcMenu(&Win, r.left, r.bottom, names, ARRAYSIZE(Themes), M_THEME, Theme); break; }
    case ID_TITLE: if (p) ShInputBox(&Win, "Page Title", "The title (it's on the browser's tab):", PageTitle, "OK", NULL, FALSE, TitleDone, NULL); break;
    case ID_PREVIEW: if (p && (!p->Modified || SavePage(p))) BrowserOpenFile(p->Path); break;
    case ID_PUBLISH: if (Site[0]) { CHAR d[300]; _snprintf(d, sizeof(d), "C:\\Inetpub\\wwwroot\\%s", SiteName); ShInputBox(&Win, "Publish Site", "Copy the site to this folder (a web server's folder, a USB stick):", d, "Publish", NULL, FALSE, PublishDone, NULL); } break;
    case ID_DESIGN: case ID_SPLIT: case ID_CODE: if (p) { EndEdit(); p->View = c->Id - ID_DESIGN; Focus = p->View == 2 ? 1 : 0; } break;
    case ID_FOLDERLIST: ShowList = !ShowList; break;
    }
    ShInvalidateWindow(&Win);
}
static VOID GetState(int Id, OFC_STATE *s)
{
    PAGE *p = Cur();
    BOOLEAN ed = EditBlock >= 0;
    switch (Id) {
    case ID_BOLD: case ID_ITALIC: case ID_UNDERLINE: case ID_LINK: s->Disabled = !ed; break;
    case ID_STYLE: s->Disabled = !ed; { static const PCSTR n[] = { "Paragraph", "Heading 1", "Heading 2", "Heading 3", "Bulleted list" }; s->Text = ed ? n[MIN(Blocks[EditBlock].Kind, 4)] : "Paragraph"; } break;
    case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: s->Disabled = !ed; s->Checked = ed && Blocks[EditBlock].Align == (UCHAR)(Id - ID_ALEFT); break;
    case ID_BULLETS: s->Disabled = !ed; break;
    case ID_NEWPAGE: case ID_PUBLISH: case ID_LINKBAR: s->Disabled = !Site[0]; break;
    case ID_PICTURE: case ID_TABLE: case ID_HR: case ID_DATE: case ID_TITLE: case ID_PREVIEW: case ID_SAVE: s->Disabled = !p; break;
    case ID_THEME: s->Disabled = !Site[0]; break;
    case ID_DESIGN: case ID_SPLIT: case ID_CODE: s->Disabled = !p; s->Checked = p && p->View == Id - ID_DESIGN; break;
    case ID_FOLDERLIST: s->Checked = ShowList; break;
    }
}
static CHAR InfoBuf[600];
static PCSTR Info(VOID)
{
    CHAR where[260] = "No site open";
    if (Site[0]) ShUtf16ToUtf8(where, sizeof(where), Site, (ULONG)wcslen(Site));
    ULONG pages = 0;
    for (ULONG i = 0; i < FileCount; i++) if (OfcHasExt(Files[i].Name, L".html") || OfcHasExt(Files[i].Name, L".htm")) pages++;
    _snprintf(InfoBuf, sizeof(InfoBuf), "Site\t%s\nLocation\t%s\nPages\t%lu\nFiles\t%lu\nTheme\t%s\nPublish\tSite > Publish Site copies it to a folder", Site[0] ? SiteName : "None", where, pages, FileCount, Themes[Theme].Name);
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
    RECT l = ListRect();
    if (ShowList && PtInRect(&l, x, y)) {
        LONG yy = l.top + 54;
        for (ULONG i = 0; i < FileCount; i++) { if (y >= yy && y < yy + 22) return EL_FILE + (int)i; yy += 22; }
        return 0;
    }
    RECT a = EditorArea();
    if (y >= a.top - TABS_H && y < a.top && x >= a.left) {
        LONG tx = a.left + 4;
        for (ULONG i = 0; i < TabCount; i++) {
            CHAR nm[110];
            _snprintf(nm, sizeof(nm), "%s%s", Tabs_[i]->Name, Tabs_[i]->Modified ? "*" : "");
            LONG tw = MIN(180, FontMeasure(Apxw.FontUi, nm) + 40);
            if (x >= tx && x < tx + tw) return x >= tx + tw - 18 ? EL_TABX + (int)i : EL_TAB + (int)i;
            tx += tw + 2;
        }
        return 0;
    }
    if (y >= a.bottom && y < a.bottom + VIEWS_H) { for (int i = 0; i < 3; i++) if (x >= a.left + 6 + i * 84 && x < a.left + 86 + i * 84) return EL_VIEW + i; return 0; }
    if (!Cur()) return 0;
    RECT cr = CodeRect(), dr = DesignRect();
    if (PtInRect(&cr, x, y)) return EL_CODE;
    if (PtInRect(&dr, x, y)) {
        Layout();
        for (ULONG i = 0; i < BlockCount; i++) { RECT r = InflateRectR(Blocks[i].R, 3); if (PtInRect(&r, x, y)) return EL_BLOCK + (int)i; }
        return EL_DESIGN;
    }
    return 0;
}
static RECT CodeTextRect(VOID) { RECT cr = CodeRect(); return (RECT){ cr.left + 46, cr.top + 2, cr.right - 4, cr.bottom - 2 }; }
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    Status[0] = 0;
    PAGE *p = Cur();
    if (id >= EL_FILE && id < EL_FILE + MAX_FILES) {
        SelFile = id - EL_FILE;
        if (Dbl && !Files[SelFile].Folder) {
            WCHAR path[300];
            ShJoinPath(path, ARRAYSIZE(path), Site, Files[SelFile].Name);
            if (OfcHasExt(path, L".html") || OfcHasExt(path, L".htm") || OfcHasExt(path, L".css")) OpenPage(path);
            else ShOpenPath(w, path);
        }
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_TABX && id < EL_TABX + MAX_TABS) { ClosePage(id - EL_TABX); ShInvalidateWindow(w); return; }
    if (id >= EL_TAB && id < EL_TAB + MAX_TABS) { EndEdit(); CurTab = id - EL_TAB; Parse(); UpdateTitle(); ShInvalidateWindow(w); return; }
    if (id >= EL_VIEW && id < EL_VIEW + 3) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_DESIGN + id - EL_VIEW, -1 }; Execute(&cmd); return; }
    if (id == EL_CODE && p) {
        EndEdit();
        Focus = 1;
        OfcTextClick(&p->Code, CodeTextRect(), x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_BLOCK && id < EL_BLOCK + MAX_BLOCKS && p) {
        int i = id - EL_BLOCK;
        if (i == EditBlock) { RECT er = Blocks[i].R; if (Blocks[i].Kind == B_LI) er.left += 24; OfcTextClick(&Ed, er, x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl); }
        else {
            /* the block's place in the source can move when the one being edited is written back */
            ULONG outer = Blocks[i].Outer;
            LONG shift = 0;
            if (EditBlock >= 0 && EditBlock < i) { ULONG before = p->Code.Len; EndEdit(); shift = (LONG)p->Code.Len - (LONG)before; }
            else EndEdit();
            for (ULONG k = 0; k < BlockCount; k++) if (Blocks[k].Outer == (ULONG)((LONG)outer + shift)) { i = (int)k; break; }
            BeginEdit(i, x, y);
        }
        Focus = 0;
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_DESIGN && p) {
        EndEdit();
        /* below everything: a new paragraph at the end */
        Layout();
        if (!BlockCount || y > Blocks[BlockCount - 1].R.bottom) { InsertHtml("<p></p>"); for (int k = (int)BlockCount - 1; k >= 0; k--) if (Blocks[k].Kind == B_P) { BeginEdit(k, -1, -1); break; } }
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
    PAGE *p = Cur();
    if (!p || Phase == DRAG_BEGIN) return;
    if (id == EL_CODE && Focus == 1) OfcTextDrag(&p->Code, CodeTextRect(), x, y);
    else if (id >= EL_BLOCK && EditBlock >= 0 && id - EL_BLOCK == EditBlock) { RECT er = Blocks[EditBlock].R; if (Blocks[EditBlock].Kind == B_LI) er.left += 24; OfcTextDrag(&Ed, er, x, y); }
    ShInvalidateWindow(w);
}
static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_STYLE && Cmd < M_STYLE + 5) SetKind((UCHAR)(Cmd - M_STYLE));
    else if (Cmd >= M_THEME && Cmd < M_THEME + (int)ARRAYSIZE(Themes)) {
        Theme = Cmd - M_THEME;
        SaveSiteIni();
        WriteCss();
        _snprintf(Status, sizeof(Status), "The %s theme is in style.css: every page that links it has the new look.", Themes[Theme].Name);
    }
    ShInvalidateWindow(w);
}
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    PAGE *p = Cur();
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (k->Code == 0x58) { c.Id = ID_PREVIEW; Execute(&c); return; }        /* F12 */
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x1F: c.Id = ID_SAVE; break;
        case 0x31: c.Id = ID_NEWPAGE; break;
        case 0x30: c.Id = ID_BOLD; break;
        case 0x17: c.Id = ID_ITALIC; break;
        case 0x16: c.Id = ID_UNDERLINE; break;
        case 0x25: c.Id = ID_LINK; break;
        case 0x2F: c.Id = ID_PASTE; break;
        case 0x2E: c.Id = ID_COPY; break;
        case 0x2D: c.Id = ID_CUT; break;
        case 0x1E:
            if (EditBlock >= 0) OfcTextSelectAll(&Ed); else if (p && Focus == 1) OfcTextSelectAll(&p->Code);
            ShInvalidateWindow(w);
            return;
        default: return;
        }
        Execute(&c);
        return;
    }
    if (!p) return;
    if (Focus == 1 && p->View != 0) {
        OfcTextKey(&p->Code, k);
        if (OfcTextChanged(&p->Code)) SourceChanged(p);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (EditBlock >= 0) {
        if (k->Code == 0x01) { EndEdit(); ShInvalidateWindow(w); return; }
        if (k->Ch == '\n' && !k->Shift) { SplitBlock(); ShInvalidateWindow(w); return; }
        if (k->Ch == '\b' && Ed.Caret == 0 && Ed.Anchor == 0 && EditBlock > 0) {
            /* Backspace at the start joins it to the one before */
            int i = EditBlock;
            BLOCK *prev = &Blocks[i - 1];
            if (prev->Kind <= B_LI && Blocks[i].Kind <= B_LI) {
                PCHAR mine = OfcStrDupN(Ed.Text ? Ed.Text : "", Ed.Len);
                EditBlock = -1;
                CHAR *t = ExAllocatePoolWithTag(NonPagedPool, 8192, 'gpPA');
                if (mine && t) {
                    ULONG pn = PlainText(p->Code.Text, prev->Inner, prev->InnerEnd, t, 8192, NULL);
                    OFC_BUF h = { 0 };
                    OfcPut(&h, p->Code.Text + prev->Inner, prev->InnerEnd - prev->Inner);
                    EscapeHtml(&h, mine, (ULONG)strlen(mine));
                    ULONG a = prev->Inner, z = Blocks[i].OuterEnd, pe = prev->InnerEnd, po = prev->OuterEnd;
                    /* the previous block's content and this one's text, then the previous block's closing tag */
                    OfcPut(&h, p->Code.Text + pe, po - pe);
                    Replace(p, a, z, h.Data, h.Len);
                    OfcBufFree(&h);
                    BeginEdit(i - 1, -1, -1);
                    Ed.Caret = Ed.Anchor = pn;
                }
                if (mine) ExFreePool(mine);
                if (t) ExFreePool(t);
                ShInvalidateWindow(w);
                return;
            }
        }
        if (k->Code == 0x48 && k->E0 && EditBlock > 0) {
            /* up from the first line: the block before */
            ULONG lines = Ed.LineCount, line = 0;
            for (ULONG q = 0; q < lines; q++) if (Ed.Caret >= Ed.Lines[q].Start) line = q;
            if (line == 0) { int i = EditBlock - 1; EndEdit(); if (i >= 0 && (ULONG)i < BlockCount) BeginEdit(i, -1, -1); ShInvalidateWindow(w); return; }
        }
        if (k->Code == 0x50 && k->E0 && (ULONG)EditBlock + 1 < BlockCount) {
            ULONG lines = Ed.LineCount, line = 0;
            for (ULONG q = 0; q < lines; q++) if (Ed.Caret >= Ed.Lines[q].Start) line = q;
            if (line + 1 >= lines) { int i = EditBlock + 1; ULONG before = p->Code.Len; ULONG outer = Blocks[i].Outer; EndEdit(); LONG sh = (LONG)p->Code.Len - (LONG)before; for (ULONG q = 0; q < BlockCount; q++) if (Blocks[q].Outer == (ULONG)((LONG)outer + sh)) i = (int)q; BeginEdit(i, -1, -1); Ed.Caret = Ed.Anchor = 0; ShInvalidateWindow(w); return; }
        }
        OfcTextKey(&Ed, k);
        if (OfcTextChanged(&Ed)) p->Modified = TRUE;
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if ((UCHAR)k->Ch >= 32 && BlockCount) { BeginEdit((int)BlockCount - 1, -1, -1); OfcTextKey(&Ed, k); ShInvalidateWindow(w); }
}
static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    PAGE *p = Cur();
    if (!p) return;
    RECT cr = CodeRect();
    if (!RectEmpty(&cr) && ShMouseY < cr.bottom) p->Code.ScrollY = MAX(0, p->Code.ScrollY - Delta * 48);
    else p->ScrollY = MAX(0, p->ScrollY - Delta * 60);
    ShInvalidateWindow(w);
}
static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if ((EditBlock >= 0 || Focus == 1) && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
}
static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    EndEdit();
    for (ULONG i = 0; i < TabCount; i++) if (Tabs_[i]->Modified) { CurTab = (int)i; Parse(); Closing = (int)i; OfcAskSave(&Win, "Apex Pages", Tabs_[i]->Name, AskCloseDone); return FALSE; }
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Ed, NULL);
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"PAGES16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1040, wa.right - wa.left - 20), wh = MIN(740, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 720;
        Win.MinH = 440;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        UpdateTitle();
        ShRegisterWindow(&Win);
        /* the site worked on last, or a new one */
        WCHAR root[260];
        if (!Args->Document && OfcDataFolder(L"My Web Sites", root, ARRAYSIZE(root))) {
            WCHAR f[300];
            ShJoinPath(f, ARRAYSIZE(f), root, L"My Site");
            HANDLE h;
            if (NT_SUCCESS(ZwOpenFile(&h, f, FILE_DIRECTORY_FILE))) { ZwClose(h); OpenSite(f); }
            else MakeSite("My Site", 1);
        }
    }
    if (Args->Document) OpenSiteDone(NULL, Args->Document);
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
