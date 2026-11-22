/*
 * workspace.c - Apex Workspace, Apex Office's synced workspaces (like SharePoint Workspace 2010).
 *
 * A workspace keeps a copy of a shared folder (a network share, a USB stick, a folder another
 * person syncs too) on this computer: work on the documents here, offline or not, and Sync
 * brings the two together again, both ways. New documents go across, changed ones replace the
 * older copy, deleted ones go from both, and when both sides changed a document, both copies
 * are kept. Each workspace also has a Discussion board that syncs the same way.
 *
 * Workspaces are folders in Documents\Apex Workspaces: Documents\ holds the files,
 * discussion.txt the board and workspace.ini the sync source and what was there last time.
 */
#include "ofc.h"

static SHWINDOW Win;
static const PCSTR Templates[] = { "Synced workspace", "Shared folder workspace", "Discussion workspace" };
static const OFC_APP App = { "Apex Workspace", RGB(0, 114, 198), RGB(0, 84, 150), OBS_INFO | OBS_NEW | OBS_HELP | OBS_EXIT, Templates, ARRAYSIZE(Templates),
                             G_WORKSPACE, "Your shared documents, synced and with you offline" };

#define MAX_WS    24
#define MAX_FILES 400
#define MAX_POSTS 300
#define NAV_W     214
#define ROW_H     24

typedef struct _WS { CHAR Name[64]; WCHAR Folder[260]; } WS;
typedef struct _DOCF { WCHAR Name[96]; LONGLONG Written; ULONGLONG Size; CHAR State[40]; } DOCF;
typedef struct _POST { ULONG Id, Topic; CHAR Author[64]; LONG Day, Minute; CHAR Subject[160]; PCHAR Body; } POST;
typedef struct _MANI { WCHAR Name[96]; LONGLONG Local, Source; } MANI;

static WS Spaces[MAX_WS];
static ULONG SpaceCount;
static int Cur = -1;
static int Tool;                        /* 0 documents, 1 discussion */
static DOCF Files[MAX_FILES];
static ULONG FileCount;
static int SelFile = -1, SelTopic = -1;
static POST *Posts[MAX_POSTS];
static ULONG PostCount;
static WCHAR Source[260];
static LONG LastSync;                   /* minutes since 2000, 0 = never */
static MANI *Mani;
static ULONG ManiCount;
static OFC_TEXT Compose, ComposeSubject;
static int ComposeFocus;                /* 0 none, 1 subject, 2 body */
static BOOLEAN NewTopic, CaretOn = TRUE;
static ULONGLONG CaretAt;
static LONG ListTop;
static CHAR Status[260];
static OFC_BAR Bar;

enum {
    ID_NEWWS = OFC_FIRST, ID_ADD, ID_OPEN, ID_DELETE, ID_SYNC, ID_SYNCALL, ID_SOURCE, ID_OPENSOURCE, ID_OPENFOLDER, ID_NEWTOPIC, ID_REPLY,
    ID_REFRESH, ID_DELWS,
};
enum { EL_WS = 3000, EL_TOOL = 3100, EL_FILE = 0x10000, EL_TOPIC = 0x20000, EL_SUBJECT = 3200, EL_BODY, EL_POST, EL_CANCEL };

static const OFC_ITEM NewItems[] = { { ID_NEWWS, OB_BUTTON, G_WORKSPACE, OF_LARGE, "New\nWorkspace", 0, "New Workspace\nA workspace synced with a shared folder." } };
static const OFC_ITEM DocItems[] = {
    { ID_ADD, OB_BUTTON, G_ATTACH, OF_LARGE, "Add\nDocuments", 0, "Add Documents\nCopy files into the workspace." },
    { ID_OPEN, OB_BUTTON, G_OPEN, 0, "Open", 0, "Open (Enter)\nOpen the document in its program." },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_ROW, "Delete", 0, "Delete (Del)\nThe next Sync deletes it from the shared folder too." },
    { ID_OPENFOLDER, OB_BUTTON, G_FOLDER, OF_ROW, "Open Folder", 0, "Open the Workspace Folder\nSee the documents in Explorer." },
};
static const OFC_ITEM SyncItems[] = {
    { ID_SYNC, OB_BUTTON, G_SYNC, OF_LARGE, "Sync", 0, "Sync Workspace (F9)\nBring this workspace and its shared folder together." },
    { ID_SOURCE, OB_BUTTON, G_FOLDER, 0, "Change Sync Source", 0, "Change Sync Source\nThe shared folder this workspace syncs with." },
    { ID_OPENSOURCE, OB_BUTTON, G_WEB, OF_ROW, "Open Source", 0, "Open the Shared Folder" },
};
static const OFC_ITEM DiscItems[] = {
    { ID_NEWTOPIC, OB_BUTTON, G_DISCUSS, OF_LARGE, "New\nTopic", 0, "New Topic\nStart a conversation on the board." },
    { ID_REPLY, OB_BUTTON, G_REPLY, OF_LARGE, "Reply", 0, "Reply\nAnswer the topic you're reading." },
};
static const OFC_GROUP HomeGroups[] = { OFC_GROUP_OF("New", NewItems, 0), OFC_GROUP_OF("Documents", DocItems, 0), OFC_GROUP_OF("Sync", SyncItems, 0), OFC_GROUP_OF("Discussion", DiscItems, 0) };
static const OFC_ITEM SyncTabItems[] = {
    { ID_SYNC, OB_BUTTON, G_SYNC, OF_LARGE, "Sync\nWorkspace", 0, "Sync Workspace (F9)" },
    { ID_SYNCALL, OB_BUTTON, G_SENDRECV, OF_LARGE, "Sync All", 0, "Sync All\nSync every workspace." },
    { ID_REFRESH, OB_BUTTON, G_REFRESH, OF_LARGE, "Refresh", 0, "Refresh (F5)\nLook at the files again." },
};
static const OFC_ITEM WsItems[] = { { ID_DELWS, OB_BUTTON, G_DELETE, OF_LARGE, "Remove\nWorkspace", 0, "Remove Workspace\nTake the workspace off this computer. The shared folder isn't touched." } };
static const OFC_GROUP SyncGroups[] = { OFC_GROUP_OF("Sync", SyncTabItems, 0), OFC_GROUP_OF("Workspace", WsItems, 0) };
static const OFC_TAB Tabs[] = { OFC_TAB_OF("Home", HomeGroups), OFC_TAB_OF("Sync", SyncGroups) };
static const OFC_ITEM Qat[] = { { ID_SYNC, OB_BUTTON, G_SYNC, 0, "Sync", 0, "Sync Workspace (F9)" } };

static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtIn(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c)
{
    RECT clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    FontDraw(s, f, r.left + 4, r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
    GdiSetClip(s, &clip);
}
static PAPXFONT F(BOOLEAN Bold) { return OfcFont(DF_BODY, 10, Bold, FALSE); }
static LONG Now(VOID) { return OfcToday() * 1440 + OfcNowMinutes(); }
static VOID WhenText(LONG M, PCHAR Out, ULONG Size)
{
    if (!M) { _snprintf(Out, Size, "never"); return; }
    CHAR d[32];
    LONG day = M / 1440, mn = M % 1440;
    if (day == OfcToday()) _snprintf(d, sizeof(d), "today"); else OfcDateText(day, d, sizeof(d));
    _snprintf(Out, Size, "%s at %ld:%02ld %s", d, (mn / 60 + 11) % 12 + 1, mn % 60, mn >= 720 ? "PM" : "AM");
}
static VOID Me(PCHAR Out, ULONG Size) { _snprintf(Out, Size, "%s", ShUserName[0] ? ShUserName : "Me"); }

/* ------------------------------------------------------------ workspaces */
static VOID DocsDir(PWCHAR Out) { ShJoinPath(Out, 260, Spaces[Cur].Folder, L"Documents"); }
static VOID IniPath(PWCHAR Out) { ShJoinPath(Out, 300, Spaces[Cur].Folder, L"workspace.ini"); }
static VOID DiscPath(PWCHAR Out) { ShJoinPath(Out, 300, Spaces[Cur].Folder, L"discussion.txt"); }
static VOID EachWs(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    PCWSTR root = Ctx;
    if (!Folder || SpaceCount >= MAX_WS) return;
    WS *w = &Spaces[SpaceCount++];
    ShJoinPath(w->Folder, ARRAYSIZE(w->Folder), root, Name);
    ShUtf16ToUtf8(w->Name, sizeof(w->Name), Name, (ULONG)wcslen(Name));
}
static VOID FindSpaces(VOID)
{
    WCHAR root[260];
    SpaceCount = 0;
    if (!OfcDataFolder(L"Apex Workspaces", root, ARRAYSIZE(root))) return;
    OfcListFolder(root, EachWs, root);
    for (ULONG i = 1; i < SpaceCount; i++) { WS t = Spaces[i]; ULONG k = i; while (k > 0 && OfcStrICmp(Spaces[k - 1].Name, t.Name) > 0) { Spaces[k] = Spaces[k - 1]; k--; } Spaces[k] = t; }
}

static VOID LoadIni(VOID)
{
    Source[0] = 0; LastSync = 0;
    if (Mani) ExFreePool(Mani);
    Mani = OfcAlloc(sizeof(MANI) * MAX_FILES);
    ManiCount = 0;
    WCHAR p[300];
    IniPath(p);
    OFC_LINES L;
    if (!OfcLinesOpen(&L, p)) return;
    PCHAR line;
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR q = line, k = OfcField(&q);
        if (!strcmp(k, "source")) { PCHAR v = OfcField(&q); OfcToWide(Source, 260, v, (ULONG)strlen(v)); }
        else if (!strcmp(k, "last")) { LONG v = 0; for (PCHAR d = OfcField(&q); isdigit_(*d); d++) v = v * 10 + (*d - '0'); LastSync = v; }
        else if (!strcmp(k, "file") && Mani && ManiCount < MAX_FILES) {
            MANI *m = &Mani[ManiCount++];
            PCHAR n = OfcField(&q);
            OfcToWide(m->Name, 96, n, (ULONG)strlen(n));
            LONGLONG a = 0, b = 0;
            for (PCHAR d = OfcField(&q); isdigit_(*d); d++) a = a * 10 + (*d - '0');
            for (PCHAR d = OfcField(&q); isdigit_(*d); d++) b = b * 10 + (*d - '0');
            m->Local = a; m->Source = b;
        }
    }
    OfcLinesClose(&L);
}
static VOID SaveIni(VOID)
{
    OFC_BUF b = { 0 };
    CHAR s[300];
    ShUtf16ToUtf8(s, sizeof(s), Source, (ULONG)wcslen(Source));
    OfcPrintf(&b, "source\t%s\r\nlast\t%ld\r\n", s, LastSync);
    for (ULONG i = 0; i < ManiCount; i++) {
        CHAR n[200];
        ShUtf16ToUtf8(n, sizeof(n), Mani[i].Name, (ULONG)wcslen(Mani[i].Name));
        OfcPrintf(&b, "file\t%s\t%I64u\t%I64u\r\n", n, (ULONGLONG)Mani[i].Local, (ULONGLONG)Mani[i].Source);
    }
    WCHAR p[300];
    IniPath(p);
    IoWriteWholeFile(p, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
}
static MANI *Known(PCWSTR Name) { for (ULONG i = 0; i < ManiCount; i++) if (!_wcsicmp(Mani[i].Name, Name)) return &Mani[i]; return NULL; }

typedef struct { DOCF *List; PULONG Count; } LISTCTX;
static VOID EachFile(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    LISTCTX *c = Ctx;
    if (Folder || *c->Count >= MAX_FILES || wcslen(Name) >= 96) return;
    DOCF *f = &c->List[(*c->Count)++];
    memset(f, 0, sizeof(*f));
    wcscpy(f->Name, Name);
    f->Written = Written;
    f->Size = Size;
}
static VOID LoadFiles(VOID)
{
    FileCount = 0;
    if (Cur < 0) return;
    WCHAR d[260];
    DocsDir(d);
    OfcMakeFolder(d);
    LISTCTX c = { Files, &FileCount };
    OfcListFolder(d, EachFile, &c);
    for (ULONG i = 1; i < FileCount; i++) { DOCF t = Files[i]; ULONG k = i; while (k > 0 && _wcsicmp(Files[k - 1].Name, t.Name) > 0) { Files[k] = Files[k - 1]; k--; } Files[k] = t; }
    for (ULONG i = 0; i < FileCount; i++) {
        MANI *m = Known(Files[i].Name);
        PCSTR st = !Source[0] ? "Not synced (no source)" : !m ? "New: not synced yet" : m->Local != Files[i].Written ? "Changed here" : "Synchronized";
        _snprintf(Files[i].State, sizeof(Files[i].State), "%s", st);
    }
}
static VOID FreePosts(VOID) { for (ULONG i = 0; i < PostCount; i++) { if (Posts[i]->Body) ExFreePool(Posts[i]->Body); ExFreePool(Posts[i]); } PostCount = 0; }
static VOID LoadPosts(VOID)
{
    FreePosts();
    if (Cur < 0) return;
    WCHAR p[300];
    DiscPath(p);
    OFC_LINES L;
    if (!OfcLinesOpen(&L, p)) return;
    PCHAR line;
    while ((line = OfcNextLine(&L)) != NULL && PostCount < MAX_POSTS) {
        PCHAR q = line, k = OfcField(&q);
        if (strcmp(k, "post")) continue;
        POST *o = OfcAlloc(sizeof(POST));
        if (!o) break;
        ULONG v;
        PCHAR f;
        v = 0; for (f = OfcField(&q); isdigit_(*f); f++) v = v * 10 + (ULONG)(*f - '0'); o->Id = v;
        v = 0; for (f = OfcField(&q); isdigit_(*f); f++) v = v * 10 + (ULONG)(*f - '0'); o->Topic = v;
        _snprintf(o->Author, sizeof(o->Author), "%s", OfcField(&q));
        LONG t = 0; for (f = OfcField(&q); isdigit_(*f); f++) t = t * 10 + (*f - '0'); o->Day = t / 1440; o->Minute = t % 1440;
        _snprintf(o->Subject, sizeof(o->Subject), "%s", OfcField(&q));
        o->Body = OfcStrDup(OfcField(&q));
        /* the same post twice (from two syncs) only once */
        BOOLEAN dup = FALSE;
        for (ULONG i = 0; i < PostCount; i++) if (Posts[i]->Id == o->Id) dup = TRUE;
        if (dup) { if (o->Body) ExFreePool(o->Body); ExFreePool(o); continue; }
        Posts[PostCount++] = o;
    }
    OfcLinesClose(&L);
}
static VOID AppendPost(ULONG Topic, PCSTR Subject, PCSTR Body)
{
    CHAR me[64];
    Me(me, sizeof(me));
    ULONG id = (ULONG)(Now() & 0xFFFFF) * 4096 + (ULONG)(ShTicks() & 4095);
    OFC_BUF b = { 0 };
    WCHAR p[300];
    DiscPath(p);
    PVOID old = NULL;
    ULONG n = 0;
    if (NT_SUCCESS(IoReadWholeFile(p, &old, &n))) { OfcPut(&b, old, n); ExFreePool(old); }
    OfcPrintf(&b, "post\t%lu\t%lu\t", id, Topic ? Topic : id);
    OfcPutEscaped(&b, me, (ULONG)strlen(me));
    OfcPrintf(&b, "\t%ld\t", Now());
    OfcPutEscaped(&b, Subject, (ULONG)strlen(Subject));
    OfcPuts(&b, "\t");
    OfcPutEscaped(&b, Body, (ULONG)strlen(Body));
    OfcPuts(&b, "\r\n");
    IoWriteWholeFile(p, b.Data, b.Len);
    OfcBufFree(&b);
}
static VOID Open(int i)
{
    Cur = i;
    SelFile = SelTopic = -1;
    ListTop = 0;
    if (Cur < 0 || (ULONG)Cur >= SpaceCount) { Cur = -1; FileCount = 0; FreePosts(); return; }
    LoadIni();
    LoadFiles();
    LoadPosts();
}

/* ------------------------------------------------------------ sync */
static BOOLEAN Exists(PCWSTR Dir)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}
static DOCF *Find(DOCF *List, ULONG Count, PCWSTR Name) { for (ULONG i = 0; i < Count; i++) if (!_wcsicmp(List[i].Name, Name)) return &List[i]; return NULL; }
static VOID ConflictName(PCWSTR Name, PWCHAR Out, ULONG Chars)
{
    CHAR me[64];
    Me(me, sizeof(me));
    WCHAR who[64];
    OfcToWide(who, 64, me, (ULONG)strlen(me));
    PCWSTR dot = wcsrchr(Name, '.');
    if (dot) _snwprintf(Out, Chars, L"%.*s (%s's copy)%s", (int)(dot - Name), Name, who, dot);
    else _snwprintf(Out, Chars, L"%s (%s's copy)", Name, who);
}
/* the discussion: every post from both sides */
static VOID MergeDiscussion(VOID)
{
    WCHAR here[300], there[300];
    DiscPath(here);
    ShJoinPath(there, ARRAYSIZE(there), Source, L".apex-discussion.txt");
    PVOID a = NULL, b = NULL;
    ULONG an = 0, bn = 0;
    IoReadWholeFile(here, &a, &an);
    IoReadWholeFile(there, &b, &bn);
    if (!a && !b) return;
    OFC_BUF out = { 0 };
    if (a) OfcPut(&out, a, an);
    if (b) {
        /* the lines that aren't here already */
        PCHAR all = OfcStrDupN(b, bn), have = a ? OfcStrDupN(a, an) : OfcStrDup("");
        for (PCHAR line = all; line && *line;) {
            PCHAR e = strchr(line, '\n');
            if (e) *e = 0;
            ULONG l = (ULONG)strlen(line);
            if (l && line[l - 1] == '\r') line[--l] = 0;
            if (l && (!have || !strstr(have, line))) { if (out.Len && out.Data[out.Len - 1] != '\n') OfcPuts(&out, "\r\n"); OfcPuts(&out, line); OfcPuts(&out, "\r\n"); }
            line = e ? e + 1 : NULL;
        }
        if (all) ExFreePool(all);
        if (have) ExFreePool(have);
    }
    if (out.Data) { IoWriteWholeFile(here, out.Data, out.Len); IoWriteWholeFile(there, out.Data, out.Len); }
    OfcBufFree(&out);
    if (a) ExFreePool(a);
    if (b) ExFreePool(b);
}
static BOOLEAN Sync(BOOLEAN Quiet)
{
    if (Cur < 0) return FALSE;
    if (!Source[0]) { if (!Quiet) _snprintf(Status, sizeof(Status), "This workspace has no folder to sync with yet. Click Change Sync Source."); return FALSE; }
    if (!Exists(Source)) { _snprintf(Status, sizeof(Status), "The shared folder isn't available (offline?). Your changes are kept here and will sync next time."); return FALSE; }
    WCHAR here[260];
    DocsDir(here);
    DOCF *there = OfcAlloc(sizeof(DOCF) * MAX_FILES);
    if (!there) return FALSE;
    ULONG tn = 0;
    LISTCTX c = { there, &tn };
    OfcListFolder(Source, EachFile, &c);
    LoadFiles();
    ULONG up = 0, down = 0, gone = 0, conflicts = 0;
    MANI *nm = OfcAlloc(sizeof(MANI) * MAX_FILES);
    ULONG nn = 0;
    if (!nm) { ExFreePool(there); return FALSE; }
    /* everything in either place */
    for (int pass = 0; pass < 2; pass++) {
        ULONG count = pass ? tn : FileCount;
        for (ULONG i = 0; i < count; i++) {
            PCWSTR name = pass ? there[i].Name : Files[i].Name;
            if (name[0] == '.' || !_wcsicmp(name, L"workspace.ini")) continue;
            DOCF *l = Find(Files, FileCount, name), *r = Find(there, tn, name);
            if (pass && l) continue;                    /* done in the first pass */
            MANI *m = Known(name);
            WCHAR lp[300], rp[300];
            ShJoinPath(lp, ARRAYSIZE(lp), here, name);
            ShJoinPath(rp, ARRAYSIZE(rp), Source, name);
            BOOLEAN lch = l && (!m || m->Local != l->Written), rch = r && (!m || m->Source != r->Written);
            if (l && r) {
                if (lch && rch && m) {
                    /* both changed: theirs keeps the name, ours is kept beside it, both sides */
                    WCHAR cn[120], lc[300], rc[300];
                    ConflictName(name, cn, ARRAYSIZE(cn));
                    ShJoinPath(lc, ARRAYSIZE(lc), here, cn);
                    ShJoinPath(rc, ARRAYSIZE(rc), Source, cn);
                    OfcCopyFile(lp, lc); OfcCopyFile(lp, rc); OfcCopyFile(rp, lp);
                    conflicts++;
                } else if (lch && (!m || !rch)) { if (!m && l->Written < r->Written) { OfcCopyFile(rp, lp); down++; } else { OfcCopyFile(lp, rp); up++; } }
                else if (rch) { OfcCopyFile(rp, lp); down++; }
            } else if (l) {
                if (m && !lch) { OfcDeleteFile(lp); gone++; continue; }   /* deleted there */
                OfcCopyFile(lp, rp); up++;
            } else if (r) {
                if (m && !rch) { OfcDeleteFile(rp); gone++; continue; }   /* deleted here */
                OfcCopyFile(rp, lp); down++;
            }
        }
    }
    /* what's there now, for next time */
    ExFreePool(there);
    there = OfcAlloc(sizeof(DOCF) * MAX_FILES);
    tn = 0;
    if (there) { LISTCTX c2 = { there, &tn }; OfcListFolder(Source, EachFile, &c2); }
    LoadFiles();
    for (ULONG i = 0; i < FileCount && nn < MAX_FILES; i++) {
        DOCF *r = there ? Find(there, tn, Files[i].Name) : NULL;
        if (!r) continue;
        wcscpy(nm[nn].Name, Files[i].Name);
        nm[nn].Local = Files[i].Written;
        nm[nn].Source = r->Written;
        nn++;
    }
    if (there) ExFreePool(there);
    ExFreePool(Mani);
    Mani = nm; ManiCount = nn;
    MergeDiscussion();
    LastSync = Now();
    SaveIni();
    LoadFiles();
    LoadPosts();
    if (!Quiet || up || down || gone || conflicts)
        _snprintf(Status, sizeof(Status), "Synced %s: %lu sent, %lu received, %lu deleted%s.", Spaces[Cur].Name, up, down, gone,
                  conflicts ? "; both copies kept of the documents changed in both places" : "");
    return TRUE;
}

/* ------------------------------------------------------------ geometry and painting */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static RECT NavRect(VOID) { RECT c = Content(); return (RECT){ c.left, c.top, c.left + NAV_W, c.bottom }; }
static RECT Main(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W + 1, c.top, c.right, c.bottom }; }
static RECT FileRow(ULONG i) { RECT m = Main(); return MakeRect(m.left, m.top + 66 + (LONG)i * ROW_H - ListTop, m.right - m.left, ROW_H); }
static ULONG Topics[MAX_POSTS], TopicCount;
static VOID CollectTopics(VOID)
{
    TopicCount = 0;
    for (ULONG i = 0; i < PostCount; i++) if (Posts[i]->Topic == Posts[i]->Id) Topics[TopicCount++] = i;
    /* newest first */
    for (ULONG i = 1; i < TopicCount; i++) {
        ULONG t = Topics[i], k = i;
        while (k > 0 && Posts[Topics[k - 1]]->Day * 1440 + Posts[Topics[k - 1]]->Minute < Posts[t]->Day * 1440 + Posts[t]->Minute) { Topics[k] = Topics[k - 1]; k--; }
        Topics[k] = t;
    }
}
#define TOPIC_W 300
static RECT TopicRow(ULONG i) { RECT m = Main(); return MakeRect(m.left, m.top + 66 + (LONG)i * 46, TOPIC_W, 46); }
static RECT ComposeRect(VOID) { RECT m = Main(); return (RECT){ m.left + TOPIC_W + 12, m.bottom - 150, m.right - 12, m.bottom - 40 }; }
static RECT SubjectRect(VOID) { RECT c = ComposeRect(); return MakeRect(c.left, c.top - 30, c.right - c.left, 24); }
static RECT PostRect(VOID) { RECT m = Main(); return MakeRect(m.right - 100, m.bottom - 34, 88, 26); }
static RECT CancelRect(VOID) { RECT m = Main(); return MakeRect(m.right - 196, m.bottom - 34, 88, 26); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, n = NavRect(), m = Main();
    if (IntersectRect(&x, &clip, &n)) {
        GdiSetClip(s, &x);
        GdiGradientRect(s, n, RGB(236, 242, 249), RGB(218, 229, 242));
        GdiFillRect(s, MakeRect(n.right - 1, n.top, 1, n.bottom - n.top), RGB(150, 166, 190));
        Txt(s, Apxw.FontUiBold, n.left + 10, n.top + 8, "Workspaces", RGB(21, 66, 139));
        LONG y = n.top + 30;
        if (!SpaceCount) Txt(s, Apxw.FontSmall, n.left + 12, y + 2, "None yet: click New Workspace.", RGB(100, 110, 130));
        for (ULONG i = 0; i < SpaceCount; i++) {
            RECT r = MakeRect(n.left + 4, y, NAV_W - 9, 24);
            if ((int)i == Cur) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == EL_WS + (int)i) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(r.left + 6, r.top, 18, 24), G_WORKSPACE, RGB(0, 100, 180));
            TxtIn(s, F((int)i == Cur), (RECT){ r.left + 28, r.top, r.right, r.bottom }, Spaces[i].Name, RGB(20, 20, 20));
            y += 25;
        }
        if (Cur >= 0) {
            y += 16;
            GdiFillRect(s, MakeRect(n.left + 8, y - 8, NAV_W - 16, 1), RGB(170, 186, 210));
            Txt(s, Apxw.FontUiBold, n.left + 10, y, "Content", RGB(21, 66, 139));
            y += 24;
            static const PCSTR tools[2] = { "Documents", "Discussion" };
            static const UCHAR glyphs[2] = { G_DOCLIB, G_DISCUSS };
            for (int t = 0; t < 2; t++) {
                RECT r = MakeRect(n.left + 4, y, NAV_W - 9, 24);
                if (t == Tool) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
                else if (w->Hot == EL_TOOL + t) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
                OfcGlyph(s, MakeRect(r.left + 6, r.top, 18, 24), glyphs[t], RGB(0, 100, 180));
                CHAR l[64];
                CollectTopics();
                _snprintf(l, sizeof(l), "%s (%lu)", tools[t], t ? TopicCount : FileCount);
                TxtIn(s, F(t == Tool), (RECT){ r.left + 28, r.top, r.right, r.bottom }, l, RGB(20, 20, 20));
                y += 25;
            }
        }
        GdiSetClip(s, &clip);
    }
    if (IntersectRect(&x, &clip, &m)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, m, RGB(255, 255, 255));
        if (Cur < 0) {
            Txt(s, OfcFont(DF_BODY, 16, FALSE, FALSE), m.left + 30, m.top + 30, "Apex Workspace", RGB(0, 84, 150));
            Txt(s, F(FALSE), m.left + 32, m.top + 64, "A workspace keeps a copy of a shared folder on this computer, so its documents are with you offline.", RGB(60, 66, 76));
            Txt(s, F(FALSE), m.left + 32, m.top + 84, "Work on them here, then Sync brings your changes and everyone else's together.", RGB(60, 66, 76));
            Txt(s, F(FALSE), m.left + 32, m.top + 114, "Click New Workspace to make one.", RGB(0, 84, 150));
        } else {
            /* the header: the workspace and its sync */
            RECT h = MakeRect(m.left, m.top, m.right - m.left, 40);
            GdiGradientRect(s, h, RGB(242, 247, 252), RGB(222, 234, 247));
            Txt(s, OfcFont(DF_BODY, 14, FALSE, FALSE), h.left + 14, h.top + 3, Spaces[Cur].Name, RGB(0, 84, 150));
            CHAR src[300], when[64], line[400];
            ShUtf16ToUtf8(src, sizeof(src), Source, (ULONG)wcslen(Source));
            WhenText(LastSync, when, sizeof(when));
            _snprintf(line, sizeof(line), Source[0] ? "Synced with %s  \xE2\x80\xA2  Last sync: %s" : "%sNot synced with a shared folder yet%s", Source[0] ? src : "", Source[0] ? when : "");
            Txt(s, Apxw.FontSmall, h.left + 16, h.top + 24, line, RGB(90, 100, 120));
            if (Tool == 0) {
                RECT hr = MakeRect(m.left, m.top + 40, m.right - m.left, 24);
                GdiGradientRect(s, hr, RGB(246, 248, 251), RGB(225, 231, 240));
                LONG cx[4] = { m.left + 30, m.right - 430, m.right - 280, m.right - 190 };
                static const PCSTR heads[4] = { "Name", "Modified", "Size", "Sync Status" };
                for (int k = 0; k < 4; k++) Txt(s, Apxw.FontUiBold, cx[k], hr.top + 4, heads[k], RGB(30, 40, 60));
                RECT body = { m.left, m.top + 66, m.right, m.bottom }, bx;
                IntersectRect(&bx, &x, &body);
                GdiSetClip(s, &bx);
                if (!FileCount) Txt(s, F(FALSE), m.left + 30, body.top + 16, "No documents yet: click Add Documents, or Sync to bring them from the shared folder.", RGB(110, 116, 126));
                for (ULONG i = 0; i < FileCount; i++) {
                    RECT r = FileRow(i);
                    if (r.top > m.bottom) break;
                    if ((int)i == SelFile) GdiFillRect(s, r, RGB(197, 222, 250));
                    else if (w->Hot == EL_FILE + (int)i) GdiFillRect(s, r, RGB(232, 242, 254));
                    if (ShIcons.Doc16) GdiDrawImage(s, ShIcons.Doc16, r.left + 8, r.top + 4, 255);
                    CHAR nm[200], d[48], sz[32];
                    ShUtf16ToUtf8(nm, sizeof(nm), Files[i].Name, (ULONG)wcslen(Files[i].Name));
                    TxtIn(s, F(FALSE), (RECT){ cx[0] - 4, r.top, cx[1] - 10, r.bottom }, nm, RGB(20, 20, 20));
                    { LARGE_INTEGER t; t.QuadPart = Files[i].Written; ShFormatTime(d, sizeof(d), t); }
                    TxtIn(s, F(FALSE), (RECT){ cx[1] - 4, r.top, cx[2] - 10, r.bottom }, d, RGB(60, 66, 76));
                    _snprintf(sz, sizeof(sz), "%I64u KB", (Files[i].Size + 1023) / 1024);
                    TxtIn(s, F(FALSE), (RECT){ cx[2] - 4, r.top, cx[3] - 10, r.bottom }, sz, RGB(60, 66, 76));
                    BOOLEAN ok = !strcmp(Files[i].State, "Synchronized");
                    if (ok) for (int q = 0; q < 6; q++) GdiFillRect(s, MakeRect(cx[3] - 16 + q, r.top + 10 + (q < 2 ? q : 4 - q / 2), 2, 2), RGB(40, 150, 60));
                    else GdiRoundRect(s, MakeRect(cx[3] - 15, r.top + 8, 8, 8), 4, RGB(240, 170, 40), RGB(240, 170, 40));
                    TxtIn(s, F(FALSE), (RECT){ cx[3] - 4, r.top, m.right, r.bottom }, Files[i].State, ok ? RGB(40, 120, 60) : RGB(160, 100, 0));
                    GdiFillRect(s, MakeRect(r.left + 6, r.bottom - 1, r.right - r.left - 12, 1), RGB(230, 233, 238));
                }
            } else {
                CollectTopics();
                RECT tl = { m.left, m.top + 40, m.left + TOPIC_W, m.bottom };
                GdiFillRect(s, tl, RGB(248, 250, 253));
                GdiFillRect(s, MakeRect(tl.right, tl.top, 1, tl.bottom - tl.top), RGB(200, 210, 225));
                GdiGradientRect(s, MakeRect(tl.left, tl.top, TOPIC_W, 24), RGB(246, 248, 251), RGB(225, 231, 240));
                Txt(s, Apxw.FontUiBold, tl.left + 10, tl.top + 4, "Topics", RGB(30, 40, 60));
                if (!TopicCount) Txt(s, F(FALSE), tl.left + 12, tl.top + 34, "No topics yet. Start one!", RGB(110, 116, 126));
                for (ULONG k = 0; k < TopicCount; k++) {
                    POST *p = Posts[Topics[k]];
                    RECT r = TopicRow(k);
                    if ((int)Topics[k] == SelTopic) GdiFillRect(s, r, RGB(197, 222, 250));
                    else if (w->Hot == EL_TOPIC + (int)k) GdiFillRect(s, r, RGB(232, 242, 254));
                    ULONG replies = 0;
                    for (ULONG i = 0; i < PostCount; i++) if (Posts[i]->Topic == p->Id && Posts[i]->Id != p->Id) replies++;
                    TxtIn(s, F(TRUE), MakeRect(r.left + 8, r.top + 3, TOPIC_W - 16, 20), p->Subject, RGB(20, 20, 20));
                    CHAR meta[120], d[32];
                    OfcDateText(p->Day, d, sizeof(d));
                    _snprintf(meta, sizeof(meta), "%s  \xE2\x80\xA2  %s  \xE2\x80\xA2  %lu %s", p->Author, d, replies, replies == 1 ? "reply" : "replies");
                    TxtIn(s, Apxw.FontSmall, MakeRect(r.left + 8, r.top + 23, TOPIC_W - 16, 18), meta, RGB(90, 100, 120));
                    GdiFillRect(s, MakeRect(r.left + 6, r.bottom - 1, TOPIC_W - 12, 1), RGB(226, 230, 236));
                }
                /* the thread */
                RECT th = { m.left + TOPIC_W + 1, m.top + 40, m.right, ComposeRect().top - (NewTopic ? 40 : 10) }, tx;
                IntersectRect(&tx, &x, &th);
                GdiSetClip(s, &tx);
                LONG y = th.top + 12;
                if (SelTopic >= 0 && !NewTopic) {
                    POST *t = Posts[SelTopic];
                    Txt(s, OfcFont(DF_BODY, 14, TRUE, FALSE), th.left + 16, y, t->Subject, RGB(20, 20, 20));
                    y += 30;
                    for (ULONG i = 0; i < PostCount; i++) {
                        POST *p = Posts[i];
                        if (p->Topic != t->Id) continue;
                        CHAR meta[120], d[32];
                        OfcDateText(p->Day, d, sizeof(d));
                        _snprintf(meta, sizeof(meta), "%s wrote, %s at %ld:%02ld %s:", p->Author, d, (p->Minute / 60 + 11) % 12 + 1, p->Minute % 60, p->Minute >= 720 ? "PM" : "AM");
                        Txt(s, F(TRUE), th.left + 16, y, meta, RGB(0, 84, 150));
                        y += 22;
                        OFC_TEXT tt;
                        OfcTextInit(&tt, F(FALSE));
                        OfcTextSet(&tt, p->Body ? p->Body : "", p->Body ? (ULONG)strlen(p->Body) : 0);
                        tt.Color = RGB(20, 20, 20);
                        LONG hgt = OfcTextHeight(&tt, th.right - th.left - 40);
                        OfcTextPaint(&tt, s, MakeRect(th.left + 24, y, th.right - th.left - 40, hgt), FALSE, FALSE);
                        OfcTextFree(&tt);
                        y += hgt + 14;
                        GdiFillRect(s, MakeRect(th.left + 16, y - 7, th.right - th.left - 32, 1), RGB(226, 230, 236));
                    }
                } else if (!NewTopic) Txt(s, F(FALSE), th.left + 16, y, "Pick a topic to read it, or click New Topic.", RGB(110, 116, 126));
                GdiSetClip(s, &x);
                /* writing a post */
                if (NewTopic || SelTopic >= 0) {
                    RECT cr = ComposeRect();
                    Txt(s, Apxw.FontUiBold, cr.left, (NewTopic ? SubjectRect().top : cr.top) - 22, NewTopic ? "New topic" : "Reply", RGB(30, 40, 60));
                    if (NewTopic) {
                        RECT sr = SubjectRect();
                        GdiFillRect(s, sr, RGB(255, 255, 255));
                        GdiRoundFrame(s, sr, 0, ComposeFocus == 1 ? RGB(229, 195, 101) : RGB(171, 182, 200));
                        ComposeSubject.Font = F(FALSE); ComposeSubject.Color = RGB(0, 0, 0);
                        if (ComposeSubject.Len || ComposeFocus == 1) OfcTextPaint(&ComposeSubject, s, (RECT){ sr.left + 5, sr.top + 4, sr.right - 4, sr.bottom - 2 }, ComposeFocus == 1, CaretOn);
                        else TxtIn(s, F(FALSE), sr, "Subject", RGB(150, 156, 166));
                    }
                    GdiFillRect(s, cr, RGB(255, 255, 255));
                    GdiRoundFrame(s, cr, 0, ComposeFocus == 2 ? RGB(229, 195, 101) : RGB(171, 182, 200));
                    Compose.Font = F(FALSE); Compose.Color = RGB(0, 0, 0);
                    if (Compose.Len || ComposeFocus == 2) OfcTextPaint(&Compose, s, (RECT){ cr.left + 6, cr.top + 5, cr.right - 5, cr.bottom - 3 }, ComposeFocus == 2, CaretOn);
                    else Txt(s, F(FALSE), cr.left + 8, cr.top + 6, NewTopic ? "What do you want to talk about?" : "Write a reply...", RGB(150, 156, 166));
                    RECT pr = PostRect(), xr = CancelRect();
                    GdiRoundRect(s, pr, 3, w->Hot == EL_POST ? RGB(60, 150, 230) : RGB(0, 114, 198), w->Hot == EL_POST ? RGB(40, 120, 200) : RGB(0, 90, 170));
                    TxtIn(s, Apxw.FontUiBold, (RECT){ pr.left + 26, pr.top, pr.right, pr.bottom }, "Post", RGB(255, 255, 255));
                    if (NewTopic) { GdiRoundRect(s, xr, 3, w->Hot == EL_CANCEL ? RGB(255, 240, 200) : RGB(246, 248, 251), RGB(225, 231, 240)); GdiRoundFrame(s, xr, 3, RGB(160, 170, 185)); TxtIn(s, Apxw.FontUi, (RECT){ xr.left + 20, xr.top, xr.right, xr.bottom }, "Cancel", RGB(20, 20, 20)); }
                }
            }
        }
        GdiSetClip(s, &clip);
    }
    OfcPaintChrome(w, s, c, &Bar, Status[0] ? Status : Cur >= 0 ? "Ready" : "", Cur >= 0 && Source[0] ? (Spaces[Cur].Name) : "");
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ commands */
static LONG NewKind;
static VOID SourceDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || Cur < 0) return;
    WCHAR p[260];
    OfcToWide(p, 260, Text, (ULONG)strlen(Text));
    ULONG n = (ULONG)wcslen(p);
    while (n > 3 && (p[n - 1] == '\\' || p[n - 1] == ' ')) p[--n] = 0;
    if (p[0] && !Exists(p)) {
        if (!OfcMakeFolder(p)) { ShErrorBox(&Win, "Apex Workspace", "That folder isn't there and couldn't be made. Type a folder like D:\\Team, or a network share."); return; }
    }
    if (_wcsicmp(p, Source)) { wcscpy(Source, p); ManiCount = 0; LastSync = 0; SaveIni(); }
    LoadFiles();
    if (Source[0]) Sync(FALSE);
    ShInvalidateWindow(&Win);
}
static VOID AskSource(VOID)
{
    CHAR cur[300];
    ShUtf16ToUtf8(cur, sizeof(cur), Source, (ULONG)wcslen(Source));
    ShInputBox(&Win, "Change Sync Source", "The shared folder to sync with (for example D:\\Team, or \\\\server\\share):", cur, "Sync", NULL, FALSE, SourceDone, NULL);
}
static VOID NameDone(PVOID Ctx, PCSTR Text, BOOLEAN Checked)
{
    UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Checked);
    if (!Text || !*Text) return;
    WCHAR root[260], f[260], n[80];
    if (!OfcDataFolder(L"Apex Workspaces", root, ARRAYSIZE(root))) { ShErrorBox(&Win, "Apex Workspace", "Workspaces need a disk to be kept on."); return; }
    OfcToWide(n, 70, Text, (ULONG)strlen(Text));
    for (PWCHAR p = n; *p; p++) if (wcschr(L"\\/:*?\"<>|", *p)) *p = '_';
    ShJoinPath(f, ARRAYSIZE(f), root, n);
    if (Exists(f)) { ShErrorBox(&Win, "Apex Workspace", "There's already a workspace with that name."); return; }
    OfcMakeFolder(f);
    FindSpaces();
    for (ULONG i = 0; i < SpaceCount; i++) if (!_wcsicmp(Spaces[i].Folder, f)) Open((int)i);
    if (Cur >= 0) {
        CHAR me[64];
        Me(me, sizeof(me));
        CHAR body[300];
        _snprintf(body, sizeof(body), "%s made this workspace. Use this board to talk about the documents in it.", me);
        AppendPost(0, "Welcome to the workspace", body);
        LoadPosts();
        Tool = NewKind == 2 ? 1 : 0;
        if (NewKind != 2) AskSource();
    }
    ShInvalidateWindow(&Win);
}
static VOID AddDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File || Cur < 0) return;
    WCHAR d[260], to[300];
    DocsDir(d);
    ShJoinPath(to, ARRAYSIZE(to), d, ShLeafName(File));
    if (NT_SUCCESS(OfcCopyFile(File, to))) _snprintf(Status, sizeof(Status), "Added. The next Sync sends it to the shared folder.");
    else ShErrorBox(&Win, "Apex Workspace", "The document couldn't be copied into the workspace.");
    LoadFiles();
    ShInvalidateWindow(&Win);
}
static VOID DeleteDone(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0 || Cur < 0 || SelFile < 0 || (ULONG)SelFile >= FileCount) return;
    WCHAR d[260], p[300];
    DocsDir(d);
    ShJoinPath(p, ARRAYSIZE(p), d, Files[SelFile].Name);
    OfcDeleteFile(p);
    SelFile = -1;
    LoadFiles();
    ShInvalidateWindow(&Win);
}
static VOID RemoveDone(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0 || Cur < 0) return;
    /* the files, the folder; the shared folder stays */
    WCHAR d[260];
    DocsDir(d);
    LoadFiles();
    for (ULONG i = 0; i < FileCount; i++) { WCHAR p[300]; ShJoinPath(p, ARRAYSIZE(p), d, Files[i].Name); OfcDeleteFile(p); }
    OfcDeleteFile(d);
    WCHAR p[300];
    IniPath(p); OfcDeleteFile(p);
    DiscPath(p); OfcDeleteFile(p);
    OfcDeleteFile(Spaces[Cur].Folder);
    FindSpaces();
    Open(SpaceCount ? 0 : -1);
    ShInvalidateWindow(&Win);
}
static VOID Post(VOID)
{
    PCHAR body = OfcStrDupN(Compose.Text ? Compose.Text : "", Compose.Len);
    PCHAR subj = OfcStrDupN(ComposeSubject.Text ? ComposeSubject.Text : "", ComposeSubject.Len);
    if (!body || !subj) return;
    if (!body[0]) { ShErrorBox(&Win, "Apex Workspace", "Write something to post first."); ExFreePool(body); ExFreePool(subj); return; }
    if (NewTopic) AppendPost(0, subj[0] ? subj : "(No subject)", body);
    else if (SelTopic >= 0) { CHAR re[180]; _snprintf(re, sizeof(re), "RE: %s", Posts[SelTopic]->Subject); AppendPost(Posts[SelTopic]->Id, re, body); }
    ULONG keep = SelTopic >= 0 && !NewTopic ? Posts[SelTopic]->Id : 0;
    BOOLEAN wasNew = NewTopic;
    ExFreePool(body); ExFreePool(subj);
    OfcTextSet(&Compose, "", 0); OfcTextSet(&ComposeSubject, "", 0);
    ComposeFocus = 0; NewTopic = FALSE;
    LoadPosts();
    SelTopic = -1;
    for (ULONG i = 0; i < PostCount; i++) if ((keep && Posts[i]->Id == keep) || (wasNew && i == PostCount - 1)) SelTopic = (int)i;
    if (Source[0]) Sync(TRUE);
    _snprintf(Status, sizeof(Status), Source[0] ? "Posted, and synced to the shared folder." : "Posted.");
}
static VOID Execute(OFC_COMMAND *c)
{
    if (c->Kind == OFC_CMD_EXIT) { ShRequestClose(&Win); return; }
    if (c->Kind == OFC_CMD_NEW) { NewKind = c->Index; ShInputBox(&Win, "New Workspace", "Name the workspace:", "Team Workspace", "Create", NULL, FALSE, NameDone, NULL); return; }
    if (c->Kind != OFC_CMD_ITEM) return;
    Status[0] = 0;
    switch (c->Id) {
    case ID_NEWWS: NewKind = 0; ShInputBox(&Win, "New Workspace", "Name the workspace:", "Team Workspace", "Create", NULL, FALSE, NameDone, NULL); break;
    case ID_ADD: if (Cur >= 0) { WCHAR f[260]; OfcDocumentsFolder(f, ARRAYSIZE(f)); ShFileDialogEx(&Win, FALSE, "Add Documents", f, NULL, NULL, "Any document", AddDone, NULL); } break;
    case ID_OPEN: if (Cur >= 0 && SelFile >= 0) { WCHAR d[260], p[300]; DocsDir(d); ShJoinPath(p, ARRAYSIZE(p), d, Files[SelFile].Name); ShOpenPath(&Win, p); } break;
    case ID_DELETE:
        if (Cur >= 0 && Tool == 0 && SelFile >= 0) {
            static PCSTR const b[] = { "Delete", "Cancel" };
            ShMessageBox(&Win, "Apex Workspace", Source[0] ? "Delete this document? The next Sync deletes it from the shared folder too, for everyone." : "Delete this document?", MB_ICON_WARNING, b, 2, 1, 1, DeleteDone, NULL);
        }
        break;
    case ID_OPENFOLDER: if (Cur >= 0) { WCHAR d[260]; DocsDir(d); ShOpenPath(&Win, d); } break;
    case ID_OPENSOURCE: if (Source[0]) ShOpenPath(&Win, Source); break;
    case ID_SYNC: Sync(FALSE); break;
    case ID_SYNCALL: {
        int keep = Cur;
        ULONG ok = 0;
        for (ULONG i = 0; i < SpaceCount; i++) { Open((int)i); if (Source[0] && Sync(TRUE)) ok++; }
        Open(keep);
        _snprintf(Status, sizeof(Status), "Synced %lu of %lu workspaces.", ok, SpaceCount);
        break;
    }
    case ID_REFRESH: if (Cur >= 0) { LoadFiles(); LoadPosts(); } break;
    case ID_SOURCE: if (Cur >= 0) AskSource(); break;
    case ID_NEWTOPIC: if (Cur >= 0) { Tool = 1; NewTopic = TRUE; ComposeFocus = 1; CaretOn = TRUE; CaretAt = ShTicks(); } break;
    case ID_REPLY: if (Cur >= 0 && SelTopic >= 0) { Tool = 1; NewTopic = FALSE; ComposeFocus = 2; } break;
    case ID_DELWS:
        if (Cur >= 0) {
            static PCSTR const b[] = { "Remove", "Cancel" };
            ShMessageBox(&Win, "Apex Workspace", "Remove this workspace from this computer? The documents in it that haven't been synced will be lost. The shared folder isn't touched.", MB_ICON_WARNING, b, 2, 1, 1, RemoveDone, NULL);
        }
        break;
    }
    ShInvalidateWindow(&Win);
}
static VOID GetState(int Id, OFC_STATE *s)
{
    switch (Id) {
    case ID_ADD: case ID_OPENFOLDER: case ID_SOURCE: case ID_NEWTOPIC: case ID_REFRESH: case ID_DELWS: s->Disabled = Cur < 0; break;
    case ID_SYNC: s->Disabled = Cur < 0 || !Source[0]; break;
    case ID_OPENSOURCE: s->Disabled = !Source[0]; break;
    case ID_OPEN: case ID_DELETE: s->Disabled = Cur < 0 || Tool != 0 || SelFile < 0; break;
    case ID_REPLY: s->Disabled = Cur < 0 || SelTopic < 0; break;
    }
}
static CHAR InfoBuf[600];
static PCSTR Info(VOID)
{
    if (Cur < 0) { _snprintf(InfoBuf, sizeof(InfoBuf), "Workspaces\t%lu\nKept in\tDocuments\\Apex Workspaces", SpaceCount); return InfoBuf; }
    CHAR src[300], here[300], when[64];
    ShUtf16ToUtf8(src, sizeof(src), Source[0] ? Source : L"None", Source[0] ? (ULONG)wcslen(Source) : 4);
    ShUtf16ToUtf8(here, sizeof(here), Spaces[Cur].Folder, (ULONG)wcslen(Spaces[Cur].Folder));
    WhenText(LastSync, when, sizeof(when));
    _snprintf(InfoBuf, sizeof(InfoBuf), "Workspace\t%s\nOn this computer\t%s\nSynced with\t%s\nLast sync\t%s\nDocuments\t%lu\nDiscussion\t%lu posts", Spaces[Cur].Name, here, src, when, FileCount, PostCount);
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
    RECT n = NavRect(), m = Main();
    if (PtInRect(&n, x, y)) {
        LONG yy = n.top + 30;
        for (ULONG i = 0; i < SpaceCount; i++) { if (y >= yy && y < yy + 24) return EL_WS + (int)i; yy += 25; }
        if (Cur >= 0) { yy += 40; for (int k = 0; k < 2; k++) { if (y >= yy && y < yy + 24) return EL_TOOL + k; yy += 25; } }
        return 0;
    }
    if (!PtInRect(&m, x, y) || Cur < 0) return 0;
    if (Tool == 0) {
        if (y < m.top + 66) return 0;
        for (ULONG i = 0; i < FileCount; i++) { RECT r = FileRow(i); if (PtInRect(&r, x, y)) return EL_FILE + (int)i; }
        return 0;
    }
    CollectTopics();
    for (ULONG k = 0; k < TopicCount; k++) { RECT r = TopicRow(k); if (PtInRect(&r, x, y)) return EL_TOPIC + (int)k; }
    if (NewTopic || SelTopic >= 0) {
        RECT cr = ComposeRect(), sr = SubjectRect(), pr = PostRect(), xr = CancelRect();
        if (PtInRect(&cr, x, y)) return EL_BODY;
        if (NewTopic && PtInRect(&sr, x, y)) return EL_SUBJECT;
        if (PtInRect(&pr, x, y)) return EL_POST;
        if (NewTopic && PtInRect(&xr, x, y)) return EL_CANCEL;
    }
    return 0;
}
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id != EL_BODY && id != EL_SUBJECT) ComposeFocus = 0;
    Status[0] = 0;
    if (id >= EL_WS && id < EL_WS + MAX_WS) { Open(id - EL_WS); ShInvalidateWindow(w); return; }
    if (id >= EL_TOOL && id < EL_TOOL + 2) { Tool = id - EL_TOOL; NewTopic = FALSE; ShInvalidateWindow(w); return; }
    if (id >= EL_FILE && id < EL_FILE + MAX_FILES) { SelFile = id - EL_FILE; if (Dbl) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_OPEN, -1 }; Execute(&cmd); } ShInvalidateWindow(w); return; }
    if (id >= EL_TOPIC && id < EL_TOPIC + MAX_POSTS) { CollectTopics(); SelTopic = (int)Topics[id - EL_TOPIC]; NewTopic = FALSE; ShInvalidateWindow(w); return; }
    if (id == EL_SUBJECT) { ComposeFocus = 1; RECT sr = SubjectRect(); OfcTextClick(&ComposeSubject, (RECT){ sr.left + 5, sr.top + 4, sr.right - 4, sr.bottom - 2 }, x, y, FALSE, Dbl); CaretOn = TRUE; CaretAt = ShTicks(); ShInvalidateWindow(w); return; }
    if (id == EL_BODY) { ComposeFocus = 2; RECT cr = ComposeRect(); OfcTextClick(&Compose, (RECT){ cr.left + 6, cr.top + 5, cr.right - 5, cr.bottom - 3 }, x, y, FALSE, Dbl); CaretOn = TRUE; CaretAt = ShTicks(); ShInvalidateWindow(w); return; }
    if (id == EL_POST) { Post(); ShInvalidateWindow(w); return; }
    if (id == EL_CANCEL) { NewTopic = FALSE; OfcTextSet(&Compose, "", 0); OfcTextSet(&ComposeSubject, "", 0); ShInvalidateWindow(w); return; }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
    ShInvalidateWindow(w);
}
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (k->Code == 0x43) { c.Id = ID_SYNC; Execute(&c); return; }        /* F9 */
    if (k->Code == 0x3F) { c.Id = ID_REFRESH; Execute(&c); return; }     /* F5 */
    if (ComposeFocus) {
        OFC_TEXT *t = ComposeFocus == 1 ? &ComposeSubject : &Compose;
        if (k->Code == 0x01) ComposeFocus = 0;
        else if (k->Ctrl && k->Ch == '\n') Post();
        else if (ComposeFocus == 1 && (k->Ch == '\n' || k->Code == 0x0F)) ComposeFocus = 2;
        else OfcTextKey(t, k);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (Tool == 0) {
        if (k->Code == 0x48 && SelFile > 0) SelFile--;
        else if (k->Code == 0x50 && SelFile + 1 < (int)FileCount) SelFile++;
        else if (k->Ch == '\n') { c.Id = ID_OPEN; Execute(&c); return; }
        else if (k->Code == 0x53) { c.Id = ID_DELETE; Execute(&c); return; }
    }
    ShInvalidateWindow(w);
}
static VOID Wheel(PSHWINDOW w, LONG Delta) { ListTop = MAX(0, ListTop - Delta * 48); ShInvalidateWindow(w); }
static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (ComposeFocus && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
    /* the files can change underneath (saved from Apex Write, say) */
    static ULONGLONG last;
    if (Cur >= 0 && Tool == 0 && ShTicks() - last > 4000) { last = ShTicks(); LoadFiles(); ShInvalidateWindow(w); }
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Compose, NULL);
        OfcTextInit(&ComposeSubject, NULL);
        ComposeSubject.SingleLine = TRUE;
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"WORKSP16.AIM");
        PAPXIMAGE ic = ShLoadImageFile(ip);
        if (ic) Win.Icon = ic;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 20), wh = MIN(700, wa.bottom - wa.top - 20);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + 10, ww, wh);
        Win.MinW = 700;
        Win.MinH = 420;
        Win.Title = "Apex Workspace";
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        ShRegisterWindow(&Win);
        FindSpaces();
        if (SpaceCount) { Open(0); if (Source[0]) Sync(TRUE); }
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
