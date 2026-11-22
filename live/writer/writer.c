/*
 * writer.c - Apex Journal Writer (WRITER.EXE, Apex Live), Milestone 32: write a post the way it
 * will look, then publish it to your journal - a web site of your own, kept in
 * Documents\Apex Live\Journals\<name>, that Apex Thundershock (or any browser) opens, and that
 * can be copied to any web host as it is.
 *
 * Like the journal writers of 2009: a Ribbon (Home, Insert, Journal), the post's title and tags
 * over the text, Edit / Preview / HTML Source along the bottom, and the journal on the right:
 * its recent posts and your drafts. Posts are .ajp files; Publish saves the post too, so a
 * published post can be opened, changed and published again.
 *
 * The Apex Live Toolbar's Journal button ("Blog This") opens a new post about the page you're on.
 */
#include "writer.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Blank post", "Photo post", "Review", "Link roundup" };
static const OFC_APP App = { "Apex Journal Writer", RGB(0, 114, 198), RGB(0, 84, 150), OBS_DOCUMENT, Templates, ARRAYSIZE(Templates),
                             G_PEN, "Write journal posts and publish them to your own web site" };

enum { EL_TITLE = 50, EL_TAGS, EL_BODY, EL_SCROLL, EL_VIEWTAB, EL_PANE_JOURNAL, EL_PANE_VIEW, EL_PANE_NEW, EL_PANE_SETTINGS,
       EL_POST = 100, EL_DRAFT = 400 };
enum {
    ID_PASTE = OFC_FIRST, ID_CUT, ID_COPY, ID_BOLD, ID_ITALIC, ID_UNDER, ID_STRIKE, ID_CODE, ID_CLEAR,
    ID_STYLE, ID_BULLETS, ID_NUMBERS, ID_QUOTE, ID_ALEFT, ID_ACENTER, ID_ARIGHT,
    ID_PUBLISH, ID_DRAFT, ID_PREVIEW, ID_PICTURE, ID_LINK, ID_UNLINK, ID_DIVIDER, ID_DATE, ID_TAGS,
    ID_JOURNAL, ID_NEWJOURNAL, ID_THEME, ID_AUTHOR, ID_ABOUT, ID_VIEWJOURNAL, ID_RENAME, ID_UNDO, ID_REDO, ID_SAVE, ID_WORDS,
};
enum { M_THEME = 2000, M_JOURNAL = 2100 };

/* ------------------------------------------------------------ the Ribbon */
static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)\nAdd text from the Clipboard." },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM FontItems[] = {
    { ID_BOLD, OB_TOGGLE, G_BOLD, OF_NOLABEL, "Bold", 0, "Bold (Ctrl+B)" },
    { ID_ITALIC, OB_TOGGLE, G_ITALIC, OF_NOLABEL, "Italic", 0, "Italic (Ctrl+I)" },
    { ID_UNDER, OB_TOGGLE, G_UNDERLINE, OF_NOLABEL, "Underline", 0, "Underline (Ctrl+U)" },
    { ID_STRIKE, OB_TOGGLE, G_STRIKE, OF_NOLABEL | OF_ROW, "Strikethrough", 0, "Strikethrough\nDraw a line through the text." },
    { ID_CODE, OB_TOGGLE, G_CODE, OF_NOLABEL, "Code", 0, "Code\nShow the text as computer code." },
    { ID_CLEAR, OB_BUTTON, G_CLEARFMT, OF_NOLABEL, "Clear Formatting", 0, "Clear Formatting\nPlain text again." },
};
static const OFC_ITEM ParaItems[] = {
    { ID_STYLE, OB_DROP, G_NONE, 0, "Style", 110, "Paragraph Style\nA heading, a quotation, code..." },
    { ID_BULLETS, OB_TOGGLE, G_BULLETS, OF_NOLABEL | OF_ROW, "Bullets", 0, "Bullets\nA list with dots." },
    { ID_NUMBERS, OB_TOGGLE, G_NUMBERS, OF_NOLABEL, "Numbering", 0, "Numbering\nA numbered list." },
    { ID_QUOTE, OB_TOGGLE, G_DISCUSS, OF_NOLABEL, "Quotation", 0, "Block Quotation\nSet off words someone else wrote." },
    { ID_ALEFT, OB_TOGGLE, G_ALEFT, OF_NOLABEL | OF_ROW, "Align Left", 0, "Align Left" },
    { ID_ACENTER, OB_TOGGLE, G_ACENTER, OF_NOLABEL, "Center", 0, "Center" },
    { ID_ARIGHT, OB_TOGGLE, G_ARIGHT, OF_NOLABEL, "Align Right", 0, "Align Right" },
};
static const OFC_ITEM HomeInsert[] = {
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture\nA photo or a picture from a file." },
    { ID_LINK, OB_BUTTON, G_LINK, OF_LARGE, "Link", 0, "Insert Link (Ctrl+K)\nLink the selected words to a web page." },
};
static const OFC_ITEM PublishItems[] = {
    { ID_PUBLISH, OB_BUTTON, G_PUBLISH, OF_LARGE, "Publish", 0, "Publish\nPut the post on your journal, then show it." },
    { ID_DRAFT, OB_BUTTON, G_SAVE, 0, "Save Draft", 0, "Save Draft (Ctrl+S)\nKeep the post to finish later." },
    { ID_PREVIEW, OB_BUTTON, G_PREVIEW, OF_ROW, "Preview", 0, "Preview (F12)\nSee the post the way your journal will show it." },
};
static const OFC_GROUP HomeGroups[] = {
    OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Font", FontItems, 0), OFC_GROUP_OF("Paragraph", ParaItems, 0),
    OFC_GROUP_OF("Insert", HomeInsert, 0), OFC_GROUP_OF("Publish", PublishItems, 0),
};
static const OFC_ITEM InsItems[] = {
    { ID_PICTURE, OB_BUTTON, G_PICTURE, OF_LARGE, "Picture", 0, "Insert Picture" },
    { ID_LINK, OB_BUTTON, G_LINK, OF_LARGE, "Link", 0, "Insert Link (Ctrl+K)" },
    { ID_UNLINK, OB_BUTTON, G_DELETE, 0, "Remove Link", 0, "Remove Link\nThe words stay; the link goes." },
    { ID_DIVIDER, OB_BUTTON, G_HRULE, OF_ROW, "Divider", 0, "Divider\nA line across the post, between parts." },
    { ID_DATE, OB_BUTTON, G_DATETIME, OF_ROW, "Date", 0, "Today's Date" },
};
static const OFC_ITEM TagItems[] = {
    { ID_TAGS, OB_BUTTON, G_TAG, OF_LARGE, "Tags", 0, "Tags\nWords your journal files the post under." },
    { ID_WORDS, OB_BUTTON, G_WORDCOUNT, OF_LARGE, "Word\nCount", 0, "Word Count" },
};
static const OFC_GROUP InsGroups[] = { OFC_GROUP_OF("Insert", InsItems, 0), OFC_GROUP_OF("Post", TagItems, 0) };
static const OFC_ITEM JourItems[] = {
    { ID_JOURNAL, OB_DROP, G_NONE, 0, "Journal", 150, "Journal\nWhich of your journals the post goes to." },
    { ID_NEWJOURNAL, OB_BUTTON, G_NEW, OF_ROW, "New Journal...", 0, "New Journal\nStart another journal." },
    { ID_RENAME, OB_BUTTON, G_PEN, OF_ROW, "Rename...", 0, "Rename the journal" },
};
static const OFC_ITEM LookItems[] = {
    { ID_THEME, OB_DROP, G_THEME, 0, "Theme", 120, "Theme\nHow your journal looks: colours and type." },
    { ID_AUTHOR, OB_BUTTON, G_ACCOUNT, OF_ROW, "Author...", 0, "Author\nThe name posts are signed with." },
    { ID_ABOUT, OB_BUTTON, G_INFO, OF_ROW, "Description...", 0, "Description\nA line about the journal, under its name." },
};
static const OFC_ITEM ViewJItems[] = {
    { ID_VIEWJOURNAL, OB_BUTTON, G_WEB, OF_LARGE, "View\nJournal", 0, "View Journal\nOpen your journal in Apex Thundershock." },
};
static const OFC_GROUP JourGroups[] = { OFC_GROUP_OF("Journal", JourItems, 0), OFC_GROUP_OF("Look", LookItems, 0), OFC_GROUP_OF("View", ViewJItems, 0) };
static const OFC_TAB Tabs[] = { OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Insert", InsGroups), OFC_TAB_OF("Journal", JourGroups) };
static const OFC_ITEM Qat[] = {
    { ID_SAVE, OB_BUTTON, G_SAVE, OF_NOLABEL, "Save", 0, "Save Draft (Ctrl+S)" },
    { ID_UNDO, OB_BUTTON, G_UNDO, OF_NOLABEL, "Undo", 0, "Undo (Ctrl+Z)" },
    { ID_REDO, OB_BUTTON, G_REDO, OF_NOLABEL, "Redo", 0, "Redo (Ctrl+Y)" },
    { ID_PUBLISH, OB_BUTTON, G_PUBLISH, OF_NOLABEL, "Publish", 0, "Publish" },
};

/* ------------------------------------------------------------ journal themes */
typedef struct { PCSTR Name; RTHEME T; ULONG Banner, Banner2, BannerInk, Back; } JTHEME;
static const JTHEME Themes[] = {
    { "Sky",      { RGB(255, 255, 255), RGB(34, 38, 46), RGB(0, 84, 150), RGB(0, 110, 200), RGB(96, 104, 118), RGB(238, 242, 247), RGB(196, 206, 220), DF_BODY, DF_HEADINGS },
      RGB(0, 120, 212), RGB(0, 84, 160), RGB(255, 255, 255), RGB(232, 240, 248) },
    { "Paper",    { RGB(253, 251, 245), RGB(48, 42, 36), RGB(110, 50, 30), RGB(150, 70, 30), RGB(120, 106, 90), RGB(240, 234, 220), RGB(210, 196, 170), DF_BOOK, DF_BASKERVILLE },
      RGB(120, 60, 36), RGB(90, 44, 26), RGB(255, 246, 230), RGB(236, 228, 210) },
    { "Midnight", { RGB(30, 34, 44), RGB(222, 226, 234), RGB(140, 200, 255), RGB(120, 190, 255), RGB(160, 168, 184), RGB(44, 50, 64), RGB(70, 78, 96), DF_BODY, DF_GEOMETRIC },
      RGB(20, 22, 30), RGB(40, 46, 66), RGB(220, 230, 255), RGB(18, 20, 26) },
    { "Forest",   { RGB(250, 252, 248), RGB(34, 44, 34), RGB(30, 90, 50), RGB(30, 120, 70), RGB(90, 110, 90), RGB(232, 240, 230), RGB(180, 200, 180), DF_BODY, DF_ROMAN },
      RGB(40, 110, 60), RGB(24, 76, 40), RGB(240, 255, 240), RGB(226, 236, 222) },
    { "Sunset",   { RGB(255, 252, 250), RGB(50, 36, 40), RGB(190, 60, 60), RGB(210, 80, 40), RGB(140, 100, 100), RGB(250, 236, 230), RGB(236, 196, 186), DF_MODERN, DF_POSTER },
      RGB(240, 110, 70), RGB(190, 60, 90), RGB(255, 255, 255), RGB(250, 232, 224) },
};

/* ------------------------------------------------------------ journals */
typedef struct { CHAR Slug[64], Title[160], Tags[160], Excerpt[240]; LONG Day; } JPOST;
#define MAX_JOURNALS 16
#define MAX_JPOSTS 200
static CHAR Journals[MAX_JOURNALS][64];
static ULONG JournalCount;
static int CurJournal = -1;
static CHAR JAuthor[64], JAbout[200];
static int JTheme;
static JPOST *JPosts;
static ULONG JPostCount;
static WCHAR JRoot[260];                    /* Documents\Apex Live\Journals */

/* the post */
static RTEXT Body;
static OFC_TEXT TitleT, TagsT, Source;
static CHAR PostJournal[64], PostSlug[64];
static LONG PostDay;
static OFC_DOC Doc;
static int Focus = EL_BODY;
static int View;                            /* 0 Edit, 1 Preview, 2 HTML Source */
static LONG ScrollY;
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt;
static CHAR Status[200];
static PCSTR const ViewNames[3] = { "Edit", "Preview", "HTML Source" };
static PCSTR const StyleNames[] = { "Normal", "Heading 1", "Heading 2", "Heading 3", "Quotation", "Bulleted", "Numbered", "Code" };

/* drafts */
#define MAX_DRAFTS 40
static CHAR DraftNames[MAX_DRAFTS][64];
static ULONG DraftCount;
static WCHAR DraftDir[260];

static OFC_BAR Bar_;
static VOID Changed(VOID) { OfcDocChanged(&Doc); }

static VOID JournalFolder(int J, PWCHAR Out)
{
    WCHAR n[64];
    OfcToWide(n, ARRAYSIZE(n), Journals[J], (ULONG)strlen(Journals[J]));
    _snwprintf(Out, 260, L"%s\\%s", JRoot, n);
}

static VOID EachJournal(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    if (!Folder || JournalCount >= MAX_JOURNALS || Name[0] == L'.') return;
    ShUtf16ToUtf8(Journals[JournalCount], sizeof(Journals[0]), Name, (ULONG)wcslen(Name));
    JournalCount++;
}

static VOID LoadJournal(int J)
{
    CurJournal = J;
    JAuthor[0] = JAbout[0] = 0;
    JTheme = 0;
    JPostCount = 0;
    if (J < 0) return;
    WCHAR f[260], p[300];
    JournalFolder(J, f);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\journal.ini", f);
    OFC_LINES L;
    if (OfcLinesOpen(&L, p)) {
        PCHAR l;
        while ((l = OfcNextLine(&L))) {
            PCHAR k = OfcField(&l), v = OfcField(&l);
            if (!k || !v) continue;
            if (!strcmp(k, "Author")) strncpy(JAuthor, v, sizeof(JAuthor) - 1);
            else if (!strcmp(k, "About")) strncpy(JAbout, v, sizeof(JAbout) - 1);
            else if (!strcmp(k, "Theme")) JTheme = (int)CLAMP(atoi_(v), 0, (LONG)ARRAYSIZE(Themes) - 1);
        }
        OfcLinesClose(&L);
    }
    if (!JAuthor[0]) strncpy(JAuthor, ShUserName, sizeof(JAuthor) - 1);
    if (!JPosts) JPosts = OfcAlloc(sizeof(JPOST) * MAX_JPOSTS);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\posts.txt", f);
    if (JPosts && OfcLinesOpen(&L, p)) {
        PCHAR l;
        while ((l = OfcNextLine(&L)) && JPostCount < MAX_JPOSTS) {
            JPOST *q = &JPosts[JPostCount];
            PCHAR a = OfcField(&l), b = OfcField(&l), c = OfcField(&l), d = OfcField(&l), e = OfcField(&l);
            if (!a || !b || !c) continue;
            memset(q, 0, sizeof(*q));
            strncpy(q->Slug, a, sizeof(q->Slug) - 1);
            strncpy(q->Title, b, sizeof(q->Title) - 1);
            q->Day = atoi_(c);
            if (d) strncpy(q->Tags, d, sizeof(q->Tags) - 1);
            if (e) strncpy(q->Excerpt, e, sizeof(q->Excerpt) - 1);
            JPostCount++;
        }
        OfcLinesClose(&L);
    }
    Body.Theme = &Themes[JTheme].T;
    Body.Dirty = TRUE;
}

static VOID SaveJournalIni(VOID)
{
    if (CurJournal < 0) return;
    WCHAR f[260], p[300];
    JournalFolder(CurJournal, f);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\journal.ini", f);
    OFC_BUF b = { 0 };
    OfcPuts(&b, "Author\t"); OfcPutEscaped(&b, JAuthor, (ULONG)strlen(JAuthor));
    OfcPuts(&b, "\nAbout\t"); OfcPutEscaped(&b, JAbout, (ULONG)strlen(JAbout));
    OfcPrintf(&b, "\nTheme\t%d\n", JTheme);
    LvWriteFile(p, &b);
    OfcBufFree(&b);
}

static VOID ScanJournals(VOID)
{
    JournalCount = 0;
    OfcListFolder(JRoot, EachJournal, NULL);
}

static int FindJournal(PCSTR Name) { for (ULONG i = 0; i < JournalCount; i++) if (!OfcStrICmp(Journals[i], Name)) return (int)i; return -1; }

static BOOLEAN MakeJournal(PCSTR Name)
{
    if (!Name[0] || JournalCount >= MAX_JOURNALS) return FALSE;
    for (PCSTR p = Name; *p; p++) if (strchr("\\/:*?\"<>|", *p)) return FALSE;
    strncpy(Journals[JournalCount], Name, sizeof(Journals[0]) - 1);
    WCHAR f[260], p[300];
    JournalFolder((int)JournalCount, f);
    if (!OfcMakeFolder(f)) return FALSE;
    _snwprintf(p, ARRAYSIZE(p), L"%s\\posts", f); OfcMakeFolder(p);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\posts\\pictures", f); OfcMakeFolder(p);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\sources", f); OfcMakeFolder(p);
    JournalCount++;
    LoadJournal((int)JournalCount - 1);
    SaveJournalIni();
    return TRUE;
}

/* drafts: the .ajp files in Documents\Apex Live\Journal Writer */
static VOID EachDraft(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    if (Folder || DraftCount >= MAX_DRAFTS || !OfcHasExt(Name, L".ajp")) return;
    ShUtf16ToUtf8(DraftNames[DraftCount], sizeof(DraftNames[0]), Name, (ULONG)wcslen(Name));
    DraftCount++;
}
static VOID ScanDrafts(VOID) { DraftCount = 0; OfcListFolder(DraftDir, EachDraft, NULL); }

/* ------------------------------------------------------------ the post's file */
static VOID SetText(OFC_TEXT *t, PCSTR s) { OfcTextSet(t, s, (ULONG)strlen(s)); }
static VOID TextOf(OFC_TEXT *t, PCHAR Out, ULONG Size) { ULONG n = MIN(t->Len, Size - 1); memcpy(Out, t->Text, n); Out[n] = 0; }

static VOID NewPost(LONG T)
{
    RtClear(&Body);
    SetText(&TitleT, "");
    SetText(&TagsT, "");
    PostSlug[0] = 0;
    PostDay = 0;
    if (CurJournal >= 0) strcpy(PostJournal, Journals[CurJournal]); else PostJournal[0] = 0;
    switch (T) {
    case 1:
        SetText(&TitleT, "Photos from ");
        RtInsert(&Body, "A few words about the pictures.", 31);
        Body.Caret = Body.Anchor = Body.Len - 1;
        break;
    case 2:
        SetText(&TitleT, "Review: ");
        RtInsert(&Body, "What it is", 10); RtSetPara(&Body, RP_H2); RtKey(&Body, &(KEY_EVENT){ .Ch = '\n' });
        RtInsert(&Body, "What I liked", 12); RtSetPara(&Body, RP_H2); RtKey(&Body, &(KEY_EVENT){ .Ch = '\n' });
        RtInsert(&Body, "What I didn't", 13); RtSetPara(&Body, RP_H2); RtKey(&Body, &(KEY_EVENT){ .Ch = '\n' });
        RtInsert(&Body, "The verdict", 11); RtSetPara(&Body, RP_H2); RtKey(&Body, &(KEY_EVENT){ .Ch = '\n' });
        break;
    case 3:
        SetText(&TitleT, "Links worth a look");
        RtInsert(&Body, "Things I read this week:", 24); RtKey(&Body, &(KEY_EVENT){ .Ch = '\n' });
        RtSetPara(&Body, RP_BULLET);
        break;
    }
    Body.UndoCount = Body.RedoCount = 0;
    Focus = T ? EL_BODY : EL_TITLE;
    TitleT.Caret = TitleT.Anchor = TitleT.Len;
    ScrollY = 0;
}

static BOOLEAN LoadPost(PCWSTR File)
{
    OFC_LINES L;
    if (!OfcLinesOpen(&L, File)) return FALSE;
    PCHAR l = OfcNextLine(&L);
    if (!l || strncmp(l, "APEXJOURNALPOST", 15)) { OfcLinesClose(&L); return FALSE; }
    RtClear(&Body);
    SetText(&TitleT, ""); SetText(&TagsT, "");
    PostJournal[0] = PostSlug[0] = 0;
    PostDay = 0;
    while ((l = OfcNextLine(&L))) {
        if (!strncmp(l, "Para\t", 5) || !strncmp(l, "Link\t", 5) || !strncmp(l, "Pic\t", 4)) { RtLoadLine(&Body, l); continue; }
        PCHAR k = OfcField(&l), v = OfcField(&l);
        if (!k || !v) continue;
        if (!strcmp(k, "Title")) SetText(&TitleT, v);
        else if (!strcmp(k, "Tags")) SetText(&TagsT, v);
        else if (!strcmp(k, "Journal")) strncpy(PostJournal, v, sizeof(PostJournal) - 1);
        else if (!strcmp(k, "Slug")) strncpy(PostSlug, v, sizeof(PostSlug) - 1);
        else if (!strcmp(k, "Date")) PostDay = atoi_(v);
    }
    OfcLinesClose(&L);
    RtLoadDone(&Body);
    int j = FindJournal(PostJournal);
    if (j >= 0 && j != CurJournal) LoadJournal(j);
    Focus = EL_BODY;
    ScrollY = 0;
    View = 0;
    return TRUE;
}

static VOID SavePostTo(OFC_BUF *b)
{
    CHAR t[300];
    OfcPuts(b, "APEXJOURNALPOST 1\nTitle\t"); TextOf(&TitleT, t, sizeof(t)); OfcPutEscaped(b, t, (ULONG)strlen(t));
    OfcPuts(b, "\nTags\t"); TextOf(&TagsT, t, sizeof(t)); OfcPutEscaped(b, t, (ULONG)strlen(t));
    OfcPuts(b, "\nJournal\t"); OfcPutEscaped(b, PostJournal, (ULONG)strlen(PostJournal));
    OfcPuts(b, "\nSlug\t"); OfcPutEscaped(b, PostSlug, (ULONG)strlen(PostSlug));
    OfcPrintf(b, "\nDate\t%ld\n", PostDay);
    RtSave(&Body, b);
}

static BOOLEAN SavePost(PCWSTR File)
{
    OFC_BUF b = { 0 };
    SavePostTo(&b);
    BOOLEAN ok = LvWriteFile(File, &b);
    OfcBufFree(&b);
    if (ok) ScanDrafts();
    return ok;
}

/* ------------------------------------------------------------ publishing */
static VOID PutCss(OFC_BUF *b, const JTHEME *t)
{
    #define C(x) ((x) >> 16 & 255), ((x) >> 8 & 255), ((x) & 255)
    OfcPrintf(b, "body{margin:0;background:rgb(%u,%u,%u);color:rgb(%u,%u,%u);font-family:%s,sans-serif;font-size:16px;line-height:1.55}\n",
              C(t->Back), C(t->T.Ink), t->T.Body == DF_BOOK ? "Georgia" : "Segoe UI");
    OfcPrintf(b, "header{background:linear-gradient(135deg,rgb(%u,%u,%u),rgb(%u,%u,%u));color:rgb(%u,%u,%u);padding:34px 24px 26px}\n",
              C(t->Banner), C(t->Banner2), C(t->BannerInk));
    OfcPrintf(b, "header a{color:rgb(%u,%u,%u);text-decoration:none;font-size:32px;font-weight:bold}\nheader p{margin:6px 0 0;opacity:.85}\n", C(t->BannerInk));
    OfcPrintf(b, "main{max-width:760px;margin:24px auto;padding:0 16px}\narticle{background:rgb(%u,%u,%u);padding:22px 28px;margin:0 0 22px;border-radius:6px;box-shadow:0 1px 4px rgba(0,0,0,.12)}\n", C(t->T.Page));
    OfcPrintf(b, "h1,h2,h3{color:rgb(%u,%u,%u)}\nh1.title{margin:0 0 4px;font-size:30px}\nh1.title a{color:inherit;text-decoration:none}\n", C(t->T.Heading));
    OfcPrintf(b, ".meta{color:rgb(%u,%u,%u);font-size:13px;margin:0 0 16px}\na{color:rgb(%u,%u,%u)}\n", C(t->T.Quote), C(t->T.Link));
    OfcPrintf(b, "blockquote{border-left:4px solid rgb(%u,%u,%u);margin:12px 0;padding:2px 16px;color:rgb(%u,%u,%u);font-style:italic}\n", C(t->T.Quote), C(t->T.Quote));
    OfcPrintf(b, "pre,code{background:rgb(%u,%u,%u);font-family:Consolas,monospace;font-size:14px;border-radius:3px}\npre{padding:10px 12px;overflow:auto}\ncode{padding:0 3px}\npre code{padding:0}\n", C(t->T.CodeBack));
    OfcPrintf(b, "hr{border:0;border-top:2px solid rgb(%u,%u,%u);margin:22px 0}\nimg{max-width:100%%;height:auto;border-radius:4px}\n", C(t->T.Rule));
    OfcPrintf(b, ".tag{display:inline-block;background:rgb(%u,%u,%u);border-radius:10px;padding:0 9px;margin-right:4px;font-size:12px}\n", C(t->T.CodeBack));
    OfcPrintf(b, ".more{font-weight:bold}\nnav{margin:10px 0 30px}\nfooter{text-align:center;color:rgb(%u,%u,%u);font-size:12px;padding:20px}\n", C(t->T.Quote));
    #undef C
}

static VOID PutHead(OFC_BUF *b, PCSTR Title, PCSTR Root)
{
    OfcPuts(b, "<!DOCTYPE html>\n<html><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width\">\n<title>");
    HtmlEscape(b, Title, (ULONG)strlen(Title));
    /* the theme's styles in the page itself: it shows the same opened from a disk, a folder or a web host */
    OfcPuts(b, "</title><meta name=\"generator\" content=\"Apex Journal Writer\">\n<style>\n");
    PutCss(b, &Themes[JTheme]);
    OfcPrintf(b, "</style></head>\n<body>\n<header><a href=\"%sindex.html\">", Root);
    HtmlEscape(b, Journals[CurJournal], (ULONG)strlen(Journals[CurJournal]));
    OfcPuts(b, "</a>");
    if (JAbout[0]) { OfcPuts(b, "<p>"); HtmlEscape(b, JAbout, (ULONG)strlen(JAbout)); OfcPuts(b, "</p>"); }
    OfcPuts(b, "</header>\n<main>\n");
}
static VOID PutFoot(OFC_BUF *b) { OfcPuts(b, "</main>\n<footer>Written with Apex Journal Writer</footer>\n</body></html>\n"); }

static VOID PutMeta(OFC_BUF *b, LONG Day, PCSTR Tags)
{
    CHAR d[64];
    OfcDateLong(Day, d, sizeof(d));
    OfcPuts(b, "<p class=\"meta\">");
    HtmlEscape(b, d, (ULONG)strlen(d));
    OfcPuts(b, " &middot; ");
    HtmlEscape(b, JAuthor, (ULONG)strlen(JAuthor));
    if (Tags[0]) {
        OfcPuts(b, " &middot; ");
        CHAR t[160];
        strncpy(t, Tags, sizeof(t) - 1);
        t[sizeof(t) - 1] = 0;
        for (PCHAR p = t; *p; ) {
            while (*p == ' ' || *p == ',') p++;
            PCHAR e = p;
            while (*e && *e != ',') e++;
            PCHAR z = e;
            while (z > p && z[-1] == ' ') z--;
            if (z > p) { OfcPuts(b, "<span class=\"tag\">"); HtmlEscape(b, p, (ULONG)(z - p)); OfcPuts(b, "</span> "); }
            p = e;
        }
    }
    OfcPuts(b, "</p>\n");
}

static VOID WriteIndex(VOID)
{
    WCHAR f[260], p[300];
    JournalFolder(CurJournal, f);
    OFC_BUF b = { 0 };
    PutHead(&b, Journals[CurJournal], "");
    if (!JPostCount) OfcPuts(&b, "<article><p>Nothing here yet.</p></article>\n");
    for (ULONG i = JPostCount; i-- > 0; ) {                      /* newest first */
        JPOST *q = &JPosts[i];
        OfcPrintf(&b, "<article><h1 class=\"title\"><a href=\"posts/%s.html\">", q->Slug);
        HtmlEscape(&b, q->Title, (ULONG)strlen(q->Title));
        OfcPuts(&b, "</a></h1>\n");
        PutMeta(&b, q->Day, q->Tags);
        OfcPuts(&b, "<p>");
        HtmlEscape(&b, q->Excerpt, (ULONG)strlen(q->Excerpt));
        OfcPrintf(&b, "</p>\n<p><a class=\"more\" href=\"posts/%s.html\">Read the post &rarr;</a></p></article>\n", q->Slug);
    }
    PutFoot(&b);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\index.html", f);
    LvWriteFile(p, &b);
    OfcBufFree(&b);
    OFC_BUF c = { 0 };
    PutCss(&c, &Themes[JTheme]);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\style.css", f);
    LvWriteFile(p, &c);
    OfcBufFree(&c);
    /* posts.txt */
    OFC_BUF l = { 0 };
    for (ULONG i = 0; i < JPostCount; i++) {
        JPOST *q = &JPosts[i];
        OfcPutEscaped(&l, q->Slug, (ULONG)strlen(q->Slug)); OfcPuts(&l, "\t");
        OfcPutEscaped(&l, q->Title, (ULONG)strlen(q->Title)); OfcPrintf(&l, "\t%ld\t", q->Day);
        OfcPutEscaped(&l, q->Tags, (ULONG)strlen(q->Tags)); OfcPuts(&l, "\t");
        OfcPutEscaped(&l, q->Excerpt, (ULONG)strlen(q->Excerpt)); OfcPuts(&l, "\n");
    }
    _snwprintf(p, ARRAYSIZE(p), L"%s\\posts.txt", f);
    LvWriteFile(p, &l);
    OfcBufFree(&l);
}

static VOID MakeSlug(PCSTR Title, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    BOOLEAN dash = FALSE;
    for (PCSTR p = Title; *p && n + 2 < Size; p++) {
        CHAR c = (CHAR)tolower_(*p);
        if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) { if (dash && n) Out[n++] = '-'; Out[n++] = c; dash = FALSE; }
        else dash = TRUE;
        if (n > 40) break;
    }
    if (!n) n = (ULONG)_snprintf(Out, Size, "post");
    Out[n] = 0;
}

static VOID OpenJournalPage(PCWSTR Sub)
{
    WCHAR f[260], p[300];
    JournalFolder(CurJournal, f);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\%s", f, Sub);
    BrowserOpenFile(p);
}

static VOID Publish(VOID)
{
    CHAR title[200];
    TextOf(&TitleT, title, sizeof(title));
    if (!title[0]) { OfcMessage(&Win, "Publish", "Give the post a title first - it goes above the post on your journal."); Focus = EL_TITLE; return; }
    if (CurJournal < 0) {
        CHAR n[64];
        _snprintf(n, sizeof(n), "%s's Journal", ShUserName);
        if (!MakeJournal(n)) { ShErrorBox(&Win, "Publish", "The journal's folder couldn't be made in Documents\\Apex Live\\Journals."); return; }
    }
    if (OfcStrICmp(PostJournal, Journals[CurJournal])) { PostSlug[0] = 0; strcpy(PostJournal, Journals[CurJournal]); }
    /* which entry: this post's (published before), or a new one with a name no other has */
    int at = -1;
    if (PostSlug[0]) for (ULONG i = 0; i < JPostCount; i++) if (!strcmp(JPosts[i].Slug, PostSlug)) at = (int)i;
    if (at < 0) {
        CHAR base[64];
        MakeSlug(title, base, sizeof(base));
        strcpy(PostSlug, base);
        for (int k = 2; ; k++) {
            BOOLEAN taken = FALSE;
            for (ULONG i = 0; i < JPostCount; i++) if (!strcmp(JPosts[i].Slug, PostSlug)) taken = TRUE;
            if (!taken) break;
            _snprintf(PostSlug, sizeof(PostSlug), "%s-%d", base, k);
        }
        if (!JPosts || JPostCount >= MAX_JPOSTS) { ShErrorBox(&Win, "Publish", "This journal has as many posts as Apex Journal Writer keeps track of. Start a new journal."); return; }
        at = (int)JPostCount++;
        PostDay = OfcToday();
    }
    if (!PostDay) PostDay = OfcToday();
    JPOST *q = &JPosts[at];
    memset(q, 0, sizeof(*q));
    strncpy(q->Slug, PostSlug, sizeof(q->Slug) - 1);
    strncpy(q->Title, title, sizeof(q->Title) - 1);
    TextOf(&TagsT, q->Tags, sizeof(q->Tags));
    q->Day = PostDay;
    /* the excerpt: the first words of the text */
    ULONG n = 0;
    for (ULONG i = 0; i < Body.Len && n + 4 < sizeof(q->Excerpt); i++) {
        CHAR c = Body.Text[i];
        if (c == RT_PICTURE || c == RT_DIVIDER) continue;
        if (c == '\n') { if (n && q->Excerpt[n - 1] != ' ') q->Excerpt[n++] = ' '; continue; }
        q->Excerpt[n++] = c;
    }
    if (n + 4 >= sizeof(q->Excerpt)) { while (n && q->Excerpt[n - 1] != ' ') n--; strcpy(q->Excerpt + n, "..."); }
    /* the post's page */
    WCHAR f[260], pics[300], p[300];
    JournalFolder(CurJournal, f);
    _snwprintf(pics, ARRAYSIZE(pics), L"%s\\posts\\pictures", f);
    OfcMakeFolder(pics);
    OFC_BUF b = { 0 };
    PutHead(&b, title, "../");
    OfcPuts(&b, "<article><h1 class=\"title\">");
    HtmlEscape(&b, title, (ULONG)strlen(title));
    OfcPuts(&b, "</h1>\n");
    PutMeta(&b, PostDay, q->Tags);
    RtHtml(&Body, &b, pics, PostSlug, "pictures/");
    OfcPuts(&b, "</article>\n<nav><a href=\"../index.html\">&larr; All posts</a></nav>\n");
    PutFoot(&b);
    WCHAR ws[64];
    OfcToWide(ws, ARRAYSIZE(ws), PostSlug, (ULONG)strlen(PostSlug));
    _snwprintf(p, ARRAYSIZE(p), L"%s\\posts\\%s.html", f, ws);
    BOOLEAN ok = LvWriteFile(p, &b);
    OfcBufFree(&b);
    if (!ok) { ShErrorBox(&Win, "Publish", "The post's page couldn't be written to the journal's folder."); return; }
    WriteIndex();
    /* the post itself, beside the journal (to open and change later) and where it was saved */
    _snwprintf(p, ARRAYSIZE(p), L"%s\\sources", f);
    OfcMakeFolder(p);
    _snwprintf(p, ARRAYSIZE(p), L"%s\\sources\\%s.ajp", f, ws);
    SavePost(p);
    if (!Doc.Path[0]) {
        _snwprintf(Doc.Path, ARRAYSIZE(Doc.Path), L"%s\\%s.ajp", DraftDir, ws);
        OfcLeafUtf8(Doc.Path, Doc.Name, sizeof(Doc.Name));
    }
    if (SavePost(Doc.Path)) { Doc.Modified = FALSE; OfcDocTitle(&Doc); OfcAddRecent(&Bar_, Doc.Path); }
    _snprintf(Status, sizeof(Status), "Published to %s", Journals[CurJournal]);
    ShPlaySound(SND_NOTIFY);
    ShFilesChanged();
    _snwprintf(p, ARRAYSIZE(p), L"posts\\%s.html", ws);
    OpenJournalPage(p);
}

/* ------------------------------------------------------------ Blog This (from the Apex Live Toolbar) */
static BOOLEAN BlogThis(PCWSTR File)
{
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(File, &d, &n))) return FALSE;
    CHAR t[1200];
    ULONG k = MIN(n, (ULONG)sizeof(t) - 1);
    memcpy(t, d, k);
    t[k] = 0;
    ExFreePool(d);
    PCHAR nl = strchr(t, '\n');
    if (!nl) return FALSE;
    *nl = 0;
    PCHAR url = nl + 1, e = strchr(url, '\n');
    if (e) *e = 0;
    OfcDocNew(&Doc, 0);
    SetText(&TitleT, t);
    RtInsert(&Body, "I came across ", 14);
    Body.Anchor = Body.Caret;
    RtInsert(&Body, t, (ULONG)strlen(t));
    Body.Anchor = Body.Caret - (ULONG)strlen(t);
    RtSetLink(&Body, url);
    Body.Anchor = Body.Caret;
    Body.TypeLink = 0;
    RtInsert(&Body, ": ", 2);
    Body.UndoCount = 0;
    Focus = EL_BODY;
    return TRUE;
}

/* ------------------------------------------------------------ the window's parts */
#define PANE_W 236
#define VIEW_H 28
#define COL_MAX 760
static RECT Area(RECT c) { RECT cc = OfcContentRect(&Bar_, c); return (RECT){ cc.left, cc.top, cc.right - PANE_W, cc.bottom - VIEW_H }; }
static RECT PaneRect(RECT c) { RECT cc = OfcContentRect(&Bar_, c); return (RECT){ cc.right - PANE_W, cc.top, cc.right, cc.bottom }; }
static RECT ViewBar(RECT c) { RECT a = Area(c); return (RECT){ a.left, a.bottom, a.right, a.bottom + VIEW_H }; }
static LONG ColW(RECT a) { return MIN(COL_MAX, a.right - a.left - 15 - 48); }
static LONG ColX(RECT a) { return a.left + (a.right - a.left - 15 - ColW(a)) / 2; }
/* in Edit: the title, the tags, then the text (each from the top of the column) */
#define TITLE_Y 22
#define TTL_H 44
#define TAGS_Y  (TITLE_Y + TTL_H + 6)
#define BODY_Y  (TAGS_Y + 40)
static RECT TitleRect(RECT c) { RECT a = Area(c); return MakeRect(ColX(a), a.top + TITLE_Y - ScrollY, ColW(a), TTL_H); }
static RECT TagsRect(RECT c) { RECT a = Area(c); return MakeRect(ColX(a) + 44, a.top + TAGS_Y - ScrollY, ColW(a) - 44, 24); }
static LONG BodyX(RECT c) { return ColX(Area(c)); }
static LONG BodyY(RECT c) { return Area(c).top + BODY_Y - ScrollY; }
static LONG ContentH(VOID) { return BODY_Y + Body.Height + 80; }

/* the preview: the journal's banner, then the post in its card */
#define PV_BANNER 110
static VOID PaintPreview(PSURFACE s, RECT a)
{
    const JTHEME *t = &Themes[JTheme];
    GdiFillRect(s, a, t->Back);
    RECT ban = MakeRect(a.left, a.top - ScrollY, a.right - a.left - 15, PV_BANNER);
    GdiGradientRect(s, ban, t->Banner, t->Banner2);
    PCSTR jn = CurJournal >= 0 ? Journals[CurJournal] : "Your Journal";
    FontDraw(s, OfcFont(t->T.Head, 26, TRUE, FALSE), ban.left + 28, ban.top + 52, jn, t->BannerInk);
    if (JAbout[0]) FontDrawFit(s, OfcFont(t->T.Body, 12, FALSE, FALSE), ban.left + 28, ban.top + 82, JAbout, t->BannerInk, ban.right - ban.left - 56);
    LONG w = ColW(a), x = ColX(a);
    LONG top = a.top + PV_BANNER + 24 - ScrollY;
    CHAR title[200];
    TextOf(&TitleT, title, sizeof(title));
    PAPXFONT tf = OfcFont(t->T.Head, 22, TRUE, FALSE);
    RECT card = MakeRect(x - 28, top, w + 56, 120 + Body.Height);
    GdiFillRect(s, MakeRect(card.left + 2, card.top + 3, card.right - card.left, card.bottom - card.top), ARGB(40, 0, 0, 0));
    GdiRoundRect(s, card, 6, t->T.Page, t->T.Page);
    FontDrawFit(s, tf, x, top + 22 + tf->Ascent, title[0] ? title : "(no title)", t->T.Heading, w);
    CHAR meta[200], d[64], tags[160];
    OfcDateLong(PostDay ? PostDay : OfcToday(), d, sizeof(d));
    TextOf(&TagsT, tags, sizeof(tags));
    _snprintf(meta, sizeof(meta), "%s  \xc2\xb7  %s%s%s", d, JAuthor, tags[0] ? "  \xc2\xb7  " : "", tags);
    FontDrawFit(s, OfcFont(t->T.Body, 9, FALSE, FALSE), x, top + 22 + tf->LineHeight + 14, meta, t->T.Quote, w);
    RtPaint(&Body, s, x, top + 22 + tf->LineHeight + 32, FALSE, FALSE);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    CHAR st[200], right[64];
    if (Status[0]) strcpy(st, Status);
    else if (PostSlug[0] && !OfcStrICmp(PostJournal, CurJournal >= 0 ? Journals[CurJournal] : "")) _snprintf(st, sizeof(st), "Published to %s%s", PostJournal, Doc.Modified ? " - changed since" : "");
    else strcpy(st, Doc.Path[0] ? "Draft" : "New post");
    _snprintf(right, sizeof(right), "%lu words", RtWords(&Body));
    OfcPaintChrome(w, s, c, &Bar_, st, right);
    RECT a = Area(c), clip = s->Clip, x;
    RtLayout(&Body, ColW(a));
    if (IntersectRect(&x, &clip, &a)) {
        GdiSetClip(s, &x);
        if (View == 1) PaintPreview(s, a);
        else if (View == 2) {
            GdiFillRect(s, a, RGB(255, 255, 255));
            OfcTextPaint(&Source, s, MakeRect(a.left + 10, a.top + 8, a.right - a.left - 20, a.bottom - a.top - 16), Focus == EL_BODY, CaretOn);
        } else {
            const RTHEME *t = Body.Theme;
            GdiFillRect(s, a, t->Page);
            RECT tr = TitleRect(c);
            OfcTextPaint(&TitleT, s, tr, Focus == EL_TITLE && ShIsActive(w), CaretOn);
            if (!TitleT.Len && Focus != EL_TITLE) FontDraw(s, TitleT.Font, tr.left + 2, tr.top + TitleT.Font->Ascent + 6, "Enter a post title", RGB(170, 176, 186));
            GdiFillRect(s, MakeRect(tr.left, tr.bottom + 1, tr.right - tr.left, 1), t->Rule);
            RECT tg = TagsRect(c);
            FontDraw(s, Apxw.FontUiBold, tg.left - 44, tg.top + 16, "Tags:", t->Quote);
            OfcTextPaint(&TagsT, s, tg, Focus == EL_TAGS && ShIsActive(w), CaretOn);
            if (!TagsT.Len && Focus != EL_TAGS) FontDraw(s, Apxw.FontUi, tg.left + 2, tg.top + 16, "words to file the post under, with commas between", RGB(170, 176, 186));
            RtPaint(&Body, s, BodyX(c), BodyY(c), Focus == EL_BODY && ShIsActive(w), CaretOn);
        }
        GdiSetClip(s, &clip);
    }
    if (View != 2) {
        LONG total = View == 1 ? PV_BANNER + 200 + Body.Height : ContentH();
        LvScrollPaint(s, MakeRect(a.right - 15, a.top, 15, a.bottom - a.top), ScrollY, a.bottom - a.top, total, w->Hot == EL_SCROLL);
    }
    /* Edit / Preview / HTML Source */
    RECT vb = ViewBar(c);
    GdiFillRect(s, vb, RGB(236, 239, 243));
    GdiFillRect(s, MakeRect(vb.left, vb.top, vb.right - vb.left, 1), RGB(196, 202, 212));
    for (int i = 0; i < 3; i++) {
        RECT r = MakeRect(vb.left + 10 + i * 110, vb.top, 104, VIEW_H - 4);
        if (i == View) { GdiRoundRect(s, r, 3, RGB(255, 255, 255), RGB(255, 255, 255)); GdiRoundFrame(s, r, 3, RGB(180, 188, 200)); GdiFillRect(s, MakeRect(r.left + 1, r.top, r.right - r.left - 2, 2), Body.Theme == &RtEditTheme ? LV_ACCENT : Themes[JTheme].Banner); }
        else if (w->Hot == EL_VIEWTAB + 0 && ShMouseX >= r.left && ShMouseX < r.right) GdiRoundRect(s, r, 3, RGB(246, 248, 250), RGB(246, 248, 250));
        LONG tw = FontMeasure(Apxw.FontUi, ViewNames[i]);
        FontDraw(s, i == View ? Apxw.FontUiBold : Apxw.FontUi, r.left + (r.right - r.left - tw) / 2, r.top + 17, ViewNames[i], RGB(30, 40, 54));
    }
    /* the journal pane */
    RECT p = PaneRect(c);
    if (IntersectRect(&x, &clip, &p)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, p, RGB(246, 248, 251), RGB(232, 237, 244));
        GdiFillRect(s, MakeRect(p.left, p.top, 1, p.bottom - p.top), RGB(190, 198, 210));
        LONG y = p.top + 14;
        FontDraw(s, Apxw.FontSmall, p.left + 14, y + 10, "JOURNAL", RGB(100, 110, 126));
        y += 18;
        RECT jr = MakeRect(p.left + 12, y, PANE_W - 24, 26);
        ShDrawCombo(s, jr, CurJournal >= 0 ? Journals[CurJournal] : "(none yet)", w->Hot == EL_PANE_JOURNAL, TRUE);
        y += 34;
        static PCSTR const acts[3] = { "View journal", "New journal...", "Journal look..." };
        for (int k = 0; k < 3; k++) {
            RECT r = MakeRect(p.left + 12, y, PANE_W - 24, 22);
            BOOLEAN hot = w->Hot == EL_PANE_VIEW + k;
            FontDraw(s, Apxw.FontUi, r.left + 4, r.top + 15, acts[k], hot ? LV_ACCENT_DARK : LV_ACCENT);
            if (hot) GdiFillRect(s, MakeRect(r.left + 4, r.top + 17, FontMeasure(Apxw.FontUi, acts[k]), 1), LV_ACCENT_DARK);
            y += 22;
        }
        y += 12;
        FontDraw(s, Apxw.FontSmall, p.left + 14, y + 10, "RECENTLY PUBLISHED", RGB(100, 110, 126));
        y += 20;
        if (!JPostCount) { FontDraw(s, Apxw.FontSmall, p.left + 16, y + 14, "Nothing published yet.", RGB(130, 138, 150)); y += 22; }
        for (ULONG i = JPostCount, shown = 0; i-- > 0 && shown < 8; shown++) {
            RECT r = MakeRect(p.left + 8, y, PANE_W - 16, 36);
            if (w->Hot == EL_POST + (int)i) GdiRoundRect(s, r, 3, RGB(255, 255, 255), RGB(255, 255, 255));
            FontDrawFit(s, Apxw.FontUi, r.left + 8, r.top + 15, JPosts[i].Title, RGB(24, 34, 50), r.right - r.left - 14);
            CHAR d[32];
            OfcDateText(JPosts[i].Day, d, sizeof(d));
            FontDraw(s, Apxw.FontSmall, r.left + 8, r.top + 30, d, RGB(120, 128, 140));
            y += 38;
        }
        y += 10;
        FontDraw(s, Apxw.FontSmall, p.left + 14, y + 10, "DRAFTS", RGB(100, 110, 126));
        y += 20;
        if (!DraftCount) { FontDraw(s, Apxw.FontSmall, p.left + 16, y + 14, "Save Draft keeps a post here.", RGB(130, 138, 150)); }
        for (ULONG i = 0; i < DraftCount && y < p.bottom - 24; i++) {
            RECT r = MakeRect(p.left + 8, y, PANE_W - 16, 24);
            if (w->Hot == EL_DRAFT + (int)i) GdiRoundRect(s, r, 3, RGB(255, 255, 255), RGB(255, 255, 255));
            CHAR n[64];
            strncpy(n, DraftNames[i], sizeof(n) - 1);
            n[sizeof(n) - 1] = 0;
            PCHAR dot = strrchr(n, '.');
            if (dot) *dot = 0;
            FontDrawFit(s, Apxw.FontUi, r.left + 8, r.top + 16, n, RGB(24, 34, 50), r.right - r.left - 14);
            y += 26;
        }
        GdiSetClip(s, &clip);
    }
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ the Ribbon's state */
static CHAR StyleText[24], JournalText[64], ThemeText[24];
static VOID GetState(int Id, OFC_STATE *s)
{
    BOOLEAN body = Focus == EL_BODY && View == 0;
    UCHAR para = RtParaAt(&Body, Body.Caret), st = RP_STYLE(para);
    switch (Id) {
    case ID_BOLD: s->Checked = RtHas(&Body, RF_BOLD); s->Disabled = !body; break;
    case ID_ITALIC: s->Checked = RtHas(&Body, RF_ITALIC); s->Disabled = !body; break;
    case ID_UNDER: s->Checked = RtHas(&Body, RF_UNDER); s->Disabled = !body; break;
    case ID_STRIKE: s->Checked = RtHas(&Body, RF_STRIKE); s->Disabled = !body; break;
    case ID_CODE: s->Checked = RtHas(&Body, RF_CODE); s->Disabled = !body; break;
    case ID_STYLE: strcpy(StyleText, StyleNames[st]); s->Text = StyleText; s->Disabled = !body; break;
    case ID_BULLETS: s->Checked = st == RP_BULLET; s->Disabled = !body; break;
    case ID_NUMBERS: s->Checked = st == RP_NUMBER; s->Disabled = !body; break;
    case ID_QUOTE: s->Checked = st == RP_QUOTE; s->Disabled = !body; break;
    case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: s->Checked = RP_ALIGN(para) == Id - ID_ALEFT; s->Disabled = !body; break;
    case ID_CLEAR: case ID_PICTURE: case ID_LINK: case ID_DIVIDER: case ID_DATE: s->Disabled = View != 0; break;
    case ID_UNLINK: s->Disabled = View != 0 || !RtLinkAt(&Body, Body.Caret); break;
    case ID_UNDO: s->Disabled = !Body.UndoCount; break;
    case ID_REDO: s->Disabled = !Body.RedoCount; break;
    case ID_JOURNAL: strncpy(JournalText, CurJournal >= 0 ? Journals[CurJournal] : "(none yet)", sizeof(JournalText) - 1); s->Text = JournalText; break;
    case ID_THEME: strcpy(ThemeText, Themes[JTheme].Name); s->Text = ThemeText; s->Disabled = CurJournal < 0; break;
    case ID_AUTHOR: case ID_ABOUT: case ID_VIEWJOURNAL: case ID_RENAME: s->Disabled = CurJournal < 0; break;
    }
}
static CHAR InfoBuf[400];
static PCSTR Info(VOID)
{
    CHAR where[260] = "Not saved yet";
    if (Doc.Path[0]) ShUtf16ToUtf8(where, sizeof(where), Doc.Path, (ULONG)wcslen(Doc.Path));
    _snprintf(InfoBuf, sizeof(InfoBuf), "Location\t%s\nJournal\t%s\nWords\t%lu\nPublished\t%s", where, CurJournal >= 0 ? Journals[CurJournal] : "(none)",
              RtWords(&Body), PostSlug[0] ? "Yes" : "Not yet");
    return InfoBuf;
}
static OFC_BAR Bar_ = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

/* ------------------------------------------------------------ doing things */
static VOID PictureDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File) return;
    int k = RtAddPicture(&Body, File);
    if (k < 0) { ShErrorBox(&Win, "Insert Picture", "That picture couldn't be read. Apex Journal Writer takes PNG, JPEG, GIF, WebP and BMP pictures."); return; }
    RtInsertSpecial(&Body, RT_PICTURE, (UCHAR)k);
    Focus = EL_BODY;
    Changed();
}
static VOID LinkDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !Text[0]) return;
    CHAR u[400];
    if (!strstr(Text, "://") && strncmp(Text, "mailto:", 7)) _snprintf(u, sizeof(u), "https://%s", Text);
    else strncpy(u, Text, sizeof(u) - 1);
    u[sizeof(u) - 1] = 0;
    if (!RtHasSel(&Body)) {                                     /* nothing picked: the address is the words */
        ULONG at = Body.Caret;
        RtInsert(&Body, Text, (ULONG)strlen(Text));
        Body.Anchor = at;
    }
    RtSetLink(&Body, u);
    Body.Anchor = Body.Caret;
    Body.TypeLink = 0;
    Changed();
}
static VOID InputDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Checked);
    if (!Text) return;
    int what = (int)(ULONG_PTR)Ctx;
    if (what == ID_NEWJOURNAL) {
        if (FindJournal(Text) >= 0) { LoadJournal(FindJournal(Text)); ShInvalidateWindow(&Win); return; }
        if (!MakeJournal(Text)) ShErrorBox(&Win, "New Journal", "That name can't be used for a journal. Leave out \\ / : * ? \" < > |.");
        else _snprintf(Status, sizeof(Status), "Your new journal, %s, is ready. Publish a post to it.", Text);
    } else if (what == ID_AUTHOR) { strncpy(JAuthor, Text, sizeof(JAuthor) - 1); SaveJournalIni(); }
    else if (what == ID_ABOUT) { strncpy(JAbout, Text, sizeof(JAbout) - 1); SaveJournalIni(); if (JPostCount) WriteIndex(); }
    else if (what == ID_RENAME && CurJournal >= 0 && Text[0] && FindJournal(Text) < 0) {
        WCHAR from[260], to[64];
        JournalFolder(CurJournal, from);
        CHAR old[64];
        strcpy(old, Journals[CurJournal]);
        strncpy(Journals[CurJournal], Text, sizeof(Journals[0]) - 1);
        OfcToWide(to, ARRAYSIZE(to), Text, (ULONG)strlen(Text));
        if (!NT_SUCCESS(ShRenameItem(from, to))) { strcpy(Journals[CurJournal], old); ShErrorBox(&Win, "Rename", "The journal couldn't be renamed."); }
        else { strcpy(PostJournal, Journals[CurJournal]); if (JPostCount) WriteIndex(); }
    }
    ShInvalidateWindow(&Win);
}

static VOID MakeSource(VOID)
{
    OFC_BUF b = { 0 };
    CHAR title[200];
    TextOf(&TitleT, title, sizeof(title));
    OfcPuts(&b, "<h1 class=\"title\">");
    HtmlEscape(&b, title, (ULONG)strlen(title));
    OfcPuts(&b, "</h1>\n");
    RtHtml(&Body, &b, NULL, PostSlug[0] ? PostSlug : "post", "pictures/");
    OfcTextSet(&Source, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
}

static VOID SetView(int V)
{
    View = V;
    ScrollY = 0;
    if (V == 2) MakeSource();
    Body.Theme = &Themes[JTheme].T;
    Body.Dirty = TRUE;
    ShInvalidateWindow(&Win);
}

static PCSTR StyleList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); return StyleNames[i]; }
static PCSTR JournalList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); return Journals[i]; }
static PCSTR ThemeList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); return Themes[i].Name; }

static VOID Execute(OFC_COMMAND *c)
{
    if (c->Kind == OFC_CMD_SAVE || c->Kind == OFC_CMD_SAVEAS) {
        /* Save goes to the drafts folder the first time */
        if (c->Kind == OFC_CMD_SAVE && !Doc.Path[0]) {
            CHAR title[120], slug[64];
            TextOf(&TitleT, title, sizeof(title));
            MakeSlug(title[0] ? title : "untitled post", slug, sizeof(slug));
            WCHAR ws[64];
            OfcToWide(ws, ARRAYSIZE(ws), slug, (ULONG)strlen(slug));
            _snwprintf(Doc.Path, ARRAYSIZE(Doc.Path), L"%s\\%s.ajp", DraftDir, ws);
            OfcLeafUtf8(Doc.Path, Doc.Name, sizeof(Doc.Name));
        }
    }
    if (OfcDocCommand(&Doc, c)) { ScanDrafts(); return; }
    RECT r = c->Anchor;
    Status[0] = 0;
    BOOLEAN body = View == 0;
    switch (c->Id) {
    case ID_PASTE: case ID_CUT: case ID_COPY: {
        KEY_EVENT k = { 0 };
        k.Ctrl = TRUE;
        k.Code = c->Id == ID_PASTE ? 0x2F : c->Id == ID_CUT ? 0x2D : 0x2E;
        if (Focus == EL_BODY && body) { if (RtKey(&Body, &k)) Changed(); }
        else if (Focus == EL_TITLE) { if (OfcTextKey(&TitleT, &k)) Changed(); }
        else if (Focus == EL_TAGS) { if (OfcTextKey(&TagsT, &k)) Changed(); }
        break;
    }
    case ID_BOLD: RtToggle(&Body, RF_BOLD); Changed(); break;
    case ID_ITALIC: RtToggle(&Body, RF_ITALIC); Changed(); break;
    case ID_UNDER: RtToggle(&Body, RF_UNDER); Changed(); break;
    case ID_STRIKE: RtToggle(&Body, RF_STRIKE); Changed(); break;
    case ID_CODE: RtToggle(&Body, RF_CODE); Changed(); break;
    case ID_CLEAR: RtClearFormat(&Body); Changed(); break;
    case ID_STYLE: OfcListOpen(&Win, r, ID_STYLE, ARRAYSIZE(StyleNames), StyleList, RP_STYLE(RtParaAt(&Body, Body.Caret)), 24, 150); break;
    case ID_BULLETS: RtSetPara(&Body, RP_BULLET); Changed(); break;
    case ID_NUMBERS: RtSetPara(&Body, RP_NUMBER); Changed(); break;
    case ID_QUOTE: RtSetPara(&Body, RP_QUOTE); Changed(); break;
    case ID_ALEFT: case ID_ACENTER: case ID_ARIGHT: RtSetAlign(&Body, (UCHAR)(c->Id - ID_ALEFT)); Changed(); break;
    case ID_PICTURE: {
        WCHAR f[260];
        if (!ShGetUserFolder(L"Pictures", f, ARRAYSIZE(f), FALSE)) wcscpy(f, L"\\SystemRoot\\MEDIA\\PICTURES");
        ShFileDialogEx(&Win, FALSE, "Insert Picture", f, NULL, NULL, "PNG, JPEG, GIF, WebP or BMP pictures", PictureDone, NULL);
        break;
    }
    case ID_LINK: {
        PCSTR cur = RtLinkAt(&Body, Body.Caret);
        ShInputBox(&Win, "Insert Link", RtHasSel(&Body) ? "The web address the words link to:" : "The web address (it's added where the cursor is):",
                   cur ? cur : "https://", "Insert", NULL, FALSE, LinkDone, NULL);
        break;
    }
    case ID_UNLINK: RtSetLink(&Body, NULL); Changed(); break;
    case ID_DIVIDER: RtInsertSpecial(&Body, RT_DIVIDER, 0); Focus = EL_BODY; Changed(); break;
    case ID_DATE: { CHAR d[64]; OfcDateLong(OfcToday(), d, sizeof(d)); RtPushUndo(&Body); RtInsert(&Body, d, (ULONG)strlen(d)); Focus = EL_BODY; Changed(); break; }
    case ID_TAGS: View = 0; Focus = EL_TAGS; TagsT.Caret = TagsT.Anchor = TagsT.Len; ScrollY = 0; break;
    case ID_WORDS: {
        CHAR t[160];
        _snprintf(t, sizeof(t), "This post has %lu words.", RtWords(&Body));
        OfcMessage(&Win, "Word Count", t);
        break;
    }
    case ID_PUBLISH: Publish(); break;
    case ID_DRAFT: case ID_SAVE: { OFC_COMMAND s = { OFC_CMD_SAVE }; Execute(&s); _snprintf(Status, sizeof(Status), "Draft saved"); break; }
    case ID_PREVIEW: SetView(View == 1 ? 0 : 1); break;
    case ID_UNDO: RtUndo(&Body); Changed(); break;
    case ID_REDO: RtRedo(&Body); Changed(); break;
    case ID_JOURNAL: if (JournalCount) OfcListOpen(&Win, r, ID_JOURNAL, (LONG)JournalCount, JournalList, CurJournal, 24, 200); else InputDone((PVOID)ID_NEWJOURNAL, NULL, FALSE); break;
    case ID_NEWJOURNAL: ShInputBox(&Win, "New Journal", "What the journal is called (it's at the top of every page):", "", "Make It", NULL, FALSE, InputDone, (PVOID)ID_NEWJOURNAL); break;
    case ID_RENAME: if (CurJournal >= 0) ShInputBox(&Win, "Rename Journal", "The journal's new name:", Journals[CurJournal], "Rename", NULL, FALSE, InputDone, (PVOID)ID_RENAME); break;
    case ID_THEME: if (CurJournal >= 0) OfcListOpen(&Win, r, ID_THEME, ARRAYSIZE(Themes), ThemeList, JTheme, 24, 150); break;
    case ID_AUTHOR: if (CurJournal >= 0) ShInputBox(&Win, "Author", "The name your posts are signed with:", JAuthor, "OK", NULL, FALSE, InputDone, (PVOID)ID_AUTHOR); break;
    case ID_ABOUT: if (CurJournal >= 0) ShInputBox(&Win, "Description", "A line about your journal, under its name:", JAbout, "OK", NULL, FALSE, InputDone, (PVOID)ID_ABOUT); break;
    case ID_VIEWJOURNAL:
        if (CurJournal >= 0) { if (!JPostCount) OfcMessage(&Win, "View Journal", "Nothing has been published to this journal yet."); else OpenJournalPage(L"index.html"); }
        break;
    }
    ShInvalidateWindow(&Win);
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    int o = OfcOverlaysHit(x, y);
    if (o) return o;
    int t = OfcHitTest(&Bar_, c, x, y);
    if (t > 0) return t;
    if (t < 0) return 0;
    RECT a = Area(c), r;
    if (x >= a.right - 15 && x < a.right && y >= a.top && y < a.bottom && View != 2) return EL_SCROLL;
    if (PtInRect(&a, x, y)) {
        if (View != 0) return EL_BODY;
        r = TitleRect(c); if (PtInRect(&r, x, y)) return EL_TITLE;
        r = TagsRect(c); r.left -= 44; if (PtInRect(&r, x, y)) return EL_TAGS;
        return EL_BODY;
    }
    r = ViewBar(c);
    if (PtInRect(&r, x, y)) return EL_VIEWTAB;
    RECT p = PaneRect(c);
    if (!PtInRect(&p, x, y)) return 0;
    LONG yy = p.top + 32;
    r = MakeRect(p.left + 12, yy, PANE_W - 24, 26); if (PtInRect(&r, x, y)) return EL_PANE_JOURNAL;
    yy += 34;
    for (int k = 0; k < 3; k++, yy += 22) { r = MakeRect(p.left + 12, yy, 140, 22); if (PtInRect(&r, x, y)) return EL_PANE_VIEW + k; }
    yy += 32;
    if (!JPostCount) yy += 22;
    for (ULONG i = JPostCount, shown = 0; i-- > 0 && shown < 8; shown++, yy += 38) { r = MakeRect(p.left + 8, yy, PANE_W - 16, 36); if (PtInRect(&r, x, y)) return EL_POST + (int)i; }
    yy += 30;
    for (ULONG i = 0; i < DraftCount; i++, yy += 26) { r = MakeRect(p.left + 8, yy, PANE_W - 16, 24); if (PtInRect(&r, x, y)) return EL_DRAFT + (int)i; }
    return 0;
}

static VOID OpenAsked(int Choice);
static WCHAR PendingOpen[300];
static VOID OpenPending(VOID) { if (PendingOpen[0]) OfcDocOpen(&Doc, PendingOpen); PendingOpen[0] = 0; ScanDrafts(); ShInvalidateWindow(&Win); }
static VOID OpenAsked(int Choice)
{
    if (Choice == 2) { PendingOpen[0] = 0; return; }
    if (Choice == 0) OfcDocSave(&Doc);
    Doc.Modified = FALSE;
    OpenPending();
}
static VOID OpenFile(PCWSTR Path)
{
    wcsncpy(PendingOpen, Path, ARRAYSIZE(PendingOpen) - 1);
    if (Doc.Modified) OfcAskSave(&Win, App.Name, Doc.Name, OpenAsked);
    else OpenPending();
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        if (f == ID_STYLE) { RtSetPara(&Body, (UCHAR)k); Focus = EL_BODY; Changed(); }
        else if (f == ID_JOURNAL || f == EL_PANE_JOURNAL) { LoadJournal((int)k); strcpy(PostJournal, Journals[k]); }
        else if (f == ID_THEME) { JTheme = (int)k; SaveJournalIni(); Body.Theme = &Themes[JTheme].T; Body.Dirty = TRUE; if (JPostCount) WriteIndex(); }
        ShInvalidateWindow(w);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    OFC_COMMAND cmd;
    if (id >= OFC_TABID && OfcClick(&Bar_, w, c, id, Dbl, &cmd)) { Execute(&cmd); return; }
    Status[0] = 0;
    RECT a = Area(c);
    switch (id) {
    case EL_TITLE: Focus = EL_TITLE; OfcTextClick(&TitleT, TitleRect(c), x, y, (ShModifiers() & SH_MOD_SHIFT), Dbl); break;
    case EL_TAGS: Focus = EL_TAGS; OfcTextClick(&TagsT, TagsRect(c), x, y, (ShModifiers() & SH_MOD_SHIFT), Dbl); break;
    case EL_BODY:
        Focus = EL_BODY;
        if (View == 2) OfcTextClick(&Source, MakeRect(a.left + 10, a.top + 8, a.right - a.left - 20, a.bottom - a.top - 16), x, y, (ShModifiers() & SH_MOD_SHIFT), Dbl);
        else if (View == 0) {
            ULONG i = RtHit(&Body, x - BodyX(c), y - BodyY(c));
            Body.Caret = i;
            if (!(ShModifiers() & SH_MOD_SHIFT)) Body.Anchor = i;
            if (Dbl) {                                                /* a word */
                ULONG s0 = i, e0 = i;
                while (s0 && OfcIsWord(Body.Text[s0 - 1])) s0--;
                while (e0 < Body.Len - 1 && OfcIsWord(Body.Text[e0])) e0++;
                Body.Anchor = s0;
                Body.Caret = e0;
            }
            RtPickUp(&Body);
        }
        break;
    case EL_VIEWTAB: { RECT vb = ViewBar(c); int v = (int)((x - vb.left - 10) / 110); if (v >= 0 && v < 3) SetView(v); return; }
    case EL_PANE_JOURNAL: if (JournalCount) { RECT p = PaneRect(c); OfcListOpen(w, MakeRect(p.left + 12, p.top + 32, PANE_W - 24, 26), EL_PANE_JOURNAL, (LONG)JournalCount, JournalList, CurJournal, 24, PANE_W - 24); } else Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_NEWJOURNAL, -1 }); break;
    case EL_PANE_VIEW: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_VIEWJOURNAL, -1 }); return;
    case EL_PANE_VIEW + 1: Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_NEWJOURNAL, -1 }); return;
    case EL_PANE_VIEW + 2: OfcShowTab(&Bar_, w, "Journal"); break;
    default:
        if (id >= EL_POST && id < EL_POST + MAX_JPOSTS && CurJournal >= 0) {
            WCHAR f[260], p[300], ws[64];
            JournalFolder(CurJournal, f);
            OfcToWide(ws, ARRAYSIZE(ws), JPosts[id - EL_POST].Slug, (ULONG)strlen(JPosts[id - EL_POST].Slug));
            _snwprintf(p, ARRAYSIZE(p), L"%s\\sources\\%s.ajp", f, ws);
            OpenFile(p);
        } else if (id >= EL_DRAFT && id < EL_DRAFT + MAX_DRAFTS) {
            WCHAR p[300], n[64];
            OfcToWide(n, ARRAYSIZE(n), DraftNames[id - EL_DRAFT], (ULONG)strlen(DraftNames[id - EL_DRAFT]));
            _snwprintf(p, ARRAYSIZE(p), L"%s\\%s", DraftDir, n);
            OpenFile(p);
        }
        break;
    }
    CaretOn = TRUE;
    CaretAt = ShTicks();
    ShInvalidateWindow(w);
}

static LONG DragGrab;
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    RECT c = ShClientRect(w), a = Area(c);
    if (id == EL_SCROLL) {
        LONG total = View == 1 ? PV_BANNER + 200 + Body.Height : ContentH();
        RECT bar = MakeRect(a.right - 15, a.top, 15, a.bottom - a.top);
        if (Phase == DRAG_BEGIN) { RECT th = LvScrollPaint(NULL, bar, ScrollY, a.bottom - a.top, total, FALSE); DragGrab = y >= th.top && y < th.bottom ? y - th.top : 12; }
        ScrollY = LvScrollDrag(bar, a.bottom - a.top, total, DragGrab, y);
        ShInvalidateWindow(w);
        return;
    }
    if (Phase == DRAG_BEGIN) return;
    if (id == EL_BODY && View == 0) {
        Body.Caret = RtHit(&Body, x - BodyX(c), y - BodyY(c));
        if (y < a.top + 10) ScrollY = MAX(0, ScrollY - 20);
        else if (y > a.bottom - 10) ScrollY += 20;
    } else if (id == EL_TITLE) OfcTextDrag(&TitleT, TitleRect(c), x, y);
    else if (id == EL_TAGS) OfcTextDrag(&TagsT, TagsRect(c), x, y);
    else if (id == EL_BODY && View == 2) OfcTextDrag(&Source, MakeRect(a.left + 10, a.top + 8, a.right - a.left - 20, a.bottom - a.top - 16), x, y);
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    if (View == 2) { Source.ScrollY = MAX(0, Source.ScrollY - Delta * 60 / 120 * 3); ShInvalidateWindow(w); return; }
    RECT a = Area(ShClientRect(w));
    LONG total = View == 1 ? PV_BANNER + 200 + Body.Height : ContentH();
    ScrollY = LvClamp(ScrollY - Delta * 3 * 20 / 120, 0, MAX(0, total - (a.bottom - a.top)));
    ShInvalidateWindow(w);
}

/* keeps the caret on screen after typing */
static VOID ShowCaret(VOID)
{
    RECT a = Area(ShClientRect(&Win));
    LONG x, y, h;
    if (!RtCaretPos(&Body, &x, &y, &h)) return;
    LONG top = BODY_Y + y, vis = a.bottom - a.top;
    if (top < ScrollY + 10) ScrollY = MAX(0, top - 10);
    else if (top + h > ScrollY + vis - 10) ScrollY = top + h - vis + 10;
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar_, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    Status[0] = 0;
    if (k->Code == 0x58) { SetView(View == 1 ? 0 : 1); return; }                       /* F12 */
    if (k->Ctrl && k->Code == 0x1F) { Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_DRAFT, -1 }); return; }   /* Ctrl+S */
    if (k->Ctrl && k->Code == 0x18) { OfcDocOpen(&Doc, NULL); return; }
    if (k->Ctrl && k->Code == 0x31) { OfcDocNew(&Doc, 0); return; }
    if (k->Ctrl && k->Code == 0x25 && View == 0) { Execute(&(OFC_COMMAND){ OFC_CMD_ITEM, ID_LINK, -1 }); return; }   /* Ctrl+K */
    if (View != 0) {
        if (View == 2 && OfcTextKey(&Source, k)) ShInvalidateWindow(w);
        else if (k->Code == 0x01) SetView(0);
        return;
    }
    if (k->Code == 0x0F) {                                                           /* Tab: title, tags, text */
        if (Focus == EL_TITLE && !k->Shift) Focus = EL_TAGS;
        else if (Focus == EL_TAGS) Focus = k->Shift ? EL_TITLE : EL_BODY;
        else if (Focus == EL_BODY && k->Shift) Focus = EL_TAGS;
        else if (Focus == EL_BODY) { RtInsert(&Body, "    ", 4); Changed(); }
        ShInvalidateWindow(w);
        return;
    }
    BOOLEAN changed = FALSE;
    if (Focus == EL_TITLE || Focus == EL_TAGS) {
        OFC_TEXT *t = Focus == EL_TITLE ? &TitleT : &TagsT;
        if (k->Ch == '\n') { Focus = Focus == EL_TITLE ? EL_BODY : EL_BODY; ShInvalidateWindow(w); return; }
        if (OfcTextKey(t, k)) changed = OfcTextChanged(t);
    } else {
        ULONG before = Body.Len, beforeU = Body.UndoCount;
        UCHAR bf = Body.TypeF;
        if (RtKey(&Body, k)) changed = Body.Len != before || Body.UndoCount != beforeU || Body.TypeF != bf;
        ShowCaret();
    }
    if (changed) Changed();
    CaretOn = TRUE;
    CaretAt = ShTicks();
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar_, w);
    if (ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidate(Area(ShClientRect(w))); }
}

static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); return OfcDocQueryClose(&Doc); }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar_, Args);
        RtInit(&Body);
        OfcTextInit(&TitleT, OfcFont(DF_HEADINGS, 20, TRUE, FALSE));
        TitleT.SingleLine = TRUE;
        OfcTextInit(&TagsT, Apxw.FontUi);
        TagsT.SingleLine = TRUE;
        OfcTextInit(&Source, OfcFont(DF_CODE, 10, FALSE, FALSE));
        Source.ReadOnly = TRUE;
        LvDataFolder(L"Journals", JRoot, ARRAYSIZE(JRoot));
        LvDataFolder(L"Journal Writer", DraftDir, ARRAYSIZE(DraftDir));
        ScanJournals();
        ScanDrafts();
        LoadJournal(JournalCount ? 0 : -1);
        Doc = (OFC_DOC){ &Win, &Bar_, L".ajp", "Apex Journal Writer posts (.ajp)", "Post", NewPost, LoadPost, SavePost };
        Win.Icon = ShIcons.Doc16;
        PAPXIMAGE ic = LvIcon(Args, L"WRITER16.AIM");
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1080, wa.right - wa.left - 20), wh = MIN(760, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 720;
        Win.MinH = 460;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.QueryClose = QueryClose;
        OfcDocInit(&Doc);
        ShRegisterWindow(&Win);
    }
    if (Args->Document) {
        PCWSTR d = Args->Document;
        ULONG n = (ULONG)wcslen(d);
        if (n > 12 && !_wcsicmp(d + n - 12, L"blogthis.txt")) BlogThis(d);
        else OfcDocOpen(&Doc, d);
    }
    OfcOpen(&Bar_, &Win, Args);
    return STATUS_SUCCESS;
}
