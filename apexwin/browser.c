/*
 * browser.c - Apex Browser, ApexOS's web browser (its Internet Explorer).
 *
 * Back, Forward, Refresh/Stop and Home, an address bar that also searches,
 * a status bar that shows where links go, forms (text boxes, check boxes,
 * lists, buttons - GET and POST), pictures, and secure sites over TLS 1.2.
 * There's no JavaScript, so pages show what they send as HTML.
 *
 * Each page loads on its own worker thread ("WebPage"): it downloads the
 * page and its style sheets, parses and styles it, hands the document over,
 * then fetches the pictures one by one. The desktop thread lays out, paints
 * and decodes the pictures (one per pass, so the window stays responsive).
 */
#include "web.h"

SHWINDOW BrowserWindow;

#define BAR_H      42
#define STATUS_H   24
#define SCROLL_W   15
#define HISTORY    40
#define HOME_URL   "apex://start"
#define SEARCH_URL "https://html.duckduckgo.com/html/?q="

enum { BR_BACK = EL_FIRST, BR_FORWARD, BR_REFRESH, BR_HOME, BR_ADDRESS, BR_GO, BR_PAGE, BR_SCROLL };

/* ------------------------------------------------------------ a page being loaded */
typedef struct _PAGELOAD {
    struct _PAGELOAD *Next;                 /* the retired list */
    CHAR Url[HTTP_URL_MAX];
    PCHAR Post;
    ULONG PostLen;
    LONG Viewport;
    volatile BOOLEAN Cancel;
    volatile LONG Phase;                    /* 0 downloading, 1 the document is ready, 2 pictures, 3 finished */
    volatile ULONG Bytes;
    volatile ULONG ImagesDone, ImagesTotal;
    WDOC *Doc;
    BOOLEAN Adopted;                        /* the window took the document */
    HTTP_RESPONSE *Resp;                    /* while downloading, for the byte count */
} PAGELOAD;

static PAGELOAD *Load;                      /* the page in the window (or coming) */
static PAGELOAD *Retired;                   /* replaced loads whose threads may still run */
static WDOC *Doc;
static WLAYOUT Lay;
static LONG ScrollY, LayoutWidth = -1;
static BOOLEAN RelayoutPending;
static ULONGLONG RelayoutAt, RefreshAt;
static CHAR RefreshUrl[HTTP_URL_MAX];
static LONG RestoreScroll = -1;

static struct { CHAR Url[HTTP_URL_MAX]; LONG Scroll; } *History;
static int HistCount, HistPos = -1;

static SH_EDIT Address;
static CHAR AddressUrl[HTTP_URL_MAX];       /* the full address the box shows (it may be cut short) */
static BOOLEAN AddressFocus;
static WNODE *Focus;                        /* a form field */
static WNODE *HotLink, *HotNode;
static CHAR Status[300];
static CHAR TitleBuf[200];
static BOOLEAN CaretOn;
static ULONGLONG CaretAt;
static LONG DragY0, DragScroll0;
static WNODE *MenuSelect;

/* ------------------------------------------------------------ built-in pages */
static const char StartPage[] =
    "<!DOCTYPE html><html><head><title>Apex Browser</title><style>"
    "body{margin:0;font-family:sans-serif;background:#f3f6fb;color:#1d2433}"
    ".top{background:#1f4e8c;color:#fff;padding:34px 20px 30px;text-align:center}"
    ".top h1{margin:0 0 4px;font-size:32px;font-weight:bold}.top p{margin:0;color:#cfe0f7;font-size:14px}"
    "form{margin:22px 0 0}input[type=text]{width:420px}"
    ".wrap{max-width:760px;margin:0 auto;padding:10px 20px 30px}"
    "h2{font-size:18px;margin:26px 0 8px;color:#1f4e8c}"
    "table.links{width:100%;border-spacing:10px}td.card{background:#fff;border:1px solid #d5dce8;padding:10px 12px;vertical-align:top;width:33%}"
    "td.card a{font-weight:bold;color:#0b57d0;text-decoration:none;font-size:15px}td.card span{color:#5a6475;font-size:13px}"
    ".tip{color:#5a6475;font-size:13px;line-height:1.5}"
    "</style></head><body>"
    "<div class=top><h1>Apex Browser</h1><p>Search the web, or type an address in the bar above.</p>"
    "<form action='https://html.duckduckgo.com/html/' method=get><input type=text name=q size=48 placeholder='Search with DuckDuckGo'> "
    "<input type=submit value='Search'></form></div>"
    "<div class=wrap><h2>Sites that work well</h2><table class=links>"
    "<tr><td class=card><a href='http://frogfind.com/'>FrogFind</a><br><span>A search engine that turns pages into simple ones</span></td>"
    "<td class=card><a href='https://en.wikipedia.org/wiki/Main_Page'>Wikipedia</a><br><span>The free encyclopedia</span></td>"
    "<td class=card><a href='http://68k.news/'>68k.news</a><br><span>Headlines from the past, today</span></td></tr>"
    "<tr><td class=card><a href='https://lite.cnn.com/'>CNN Lite</a><br><span>The news, text only</span></td>"
    "<td class=card><a href='https://text.npr.org/'>NPR Text</a><br><span>National Public Radio, text only</span></td>"
    "<td class=card><a href='https://news.ycombinator.com/'>Hacker News</a><br><span>Links and discussion</span></td></tr>"
    "<tr><td class=card><a href='http://info.cern.ch/hypertext/WWW/TheProject.html'>The first website</a><br><span>CERN, 1991</span></td>"
    "<td class=card><a href='https://www.gutenberg.org/'>Project Gutenberg</a><br><span>Free books to read</span></td>"
    "<td class=card><a href='https://wiby.me/'>Wiby</a><br><span>A search engine for the classic web</span></td></tr>"
    "</table>"
    "<h2>Good to know</h2><p class=tip>Apex Browser shows pages the way they're written in HTML and CSS. It doesn't run "
    "JavaScript, so some modern sites look plain or ask you to turn it on. Secure sites (https) work when they offer "
    "TLS 1.2. Press <b>F5</b> to reload, <b>Alt+Left</b> to go back, and <b>Ctrl+L</b> to type an address.</p></div>"
    "</body></html>";

static PCHAR BuildPage(PCSTR Title, PCSTR Heading, PCSTR Body, PCSTR Detail, PULONG Len)
{
    ULONG n = 2048 + (ULONG)strlen(Body) + (Detail ? (ULONG)strlen(Detail) : 0);
    PCHAR p = ExAllocatePoolWithTag(NonPagedPool, n, 'gPbW');
    if (!p) return NULL;
    _snprintf(p, n,
        "<html><head><title>%s</title><style>body{font-family:sans-serif;margin:40px 60px;color:#222;background:#fff}"
        "h1{font-size:24px;color:#1f4e8c;font-weight:normal}p{font-size:15px;line-height:1.5}"
        ".d{color:#666;font-size:13px;border-top:1px solid #ddd;padding-top:8px;margin-top:24px}</style></head>"
        "<body><h1>%s</h1><p>%s</p>%s%s%s<p><a href='apex://start'>Go to the start page</a></p></body></html>",
        Title, Heading, Body, Detail ? "<p class=d>" : "", Detail ? Detail : "", Detail ? "</p>" : "");
    *Len = (ULONG)strlen(p);
    return p;
}

/* text into HTML-safe text */
static PCHAR Escape(PCSTR S, ULONG Len, PULONG OutLen)
{
    PCHAR o = ExAllocatePoolWithTag(NonPagedPool, Len * 5 + 64, 'gPbW');
    if (!o) return NULL;
    ULONG k = 0;
    for (ULONG i = 0; i < Len; i++) {
        CHAR c = S[i];
        if (c == '<') { memcpy(o + k, "&lt;", 4); k += 4; }
        else if (c == '>') { memcpy(o + k, "&gt;", 4); k += 4; }
        else if (c == '&') { memcpy(o + k, "&amp;", 5); k += 5; }
        else o[k++] = c;
    }
    o[k] = 0;
    *OutLen = k;
    return o;
}

/* file:///C:/folder/page.html -> C:\folder\page.html */
static BOOLEAN FilePath(PCSTR Url, PWCHAR Out, ULONG Chars)
{
    if (_strnicmp(Url, "file:", 5)) return FALSE;
    PCSTR p = Url + 5;
    while (*p == '/') p++;
    ULONG n = 0;
    for (; *p && n + 1 < Chars; p++) {
        CHAR c = *p;
        if (c == '%' && isxdigit((UCHAR)p[1]) && isxdigit((UCHAR)p[2])) {
            c = (CHAR)(((isdigit((UCHAR)p[1]) ? p[1] - '0' : (p[1] | 32) - 'a' + 10) << 4) | (isdigit((UCHAR)p[2]) ? p[2] - '0' : (p[2] | 32) - 'a' + 10));
            p += 2;
        }
        Out[n++] = c == '/' ? L'\\' : (WCHAR)(UCHAR)c;
    }
    Out[n] = 0;
    return n > 2;
}

/* ------------------------------------------------------------ the worker */
/* a script's text for the page (an ApexJsMalloc'd copy), on the loader's thread */
static PCHAR FetchScript(PVOID Ctx, PCSTR Url, PULONG Len)
{
    PAGELOAD *P = Ctx;
    PCHAR out = NULL;
    WCHAR fpath[260];
    if (FilePath(Url, fpath, ARRAYSIZE(fpath))) {
        PVOID d;
        ULONG n;
        if (NT_SUCCESS(IoReadWholeFile(fpath, &d, &n))) {
            out = ApexJsMalloc(n + 1);
            if (out) { memcpy(out, d, n); out[n] = 0; *Len = n; }
            ExFreePool(d);
        }
        return out;
    }
    if (_strnicmp(Url, "http", 4) || P->Cancel) return NULL;
    HTTP_RESPONSE *R = ExAllocatePoolZero(NonPagedPool, sizeof(HTTP_RESPONSE), 'pRbW');
    if (!R) return NULL;
    if (NT_SUCCESS(HttpRequest(Url, NULL, NULL, NULL, 0, R, &P->Cancel)) && R->Status == 200 && R->Body && R->BodyLen < (4u << 20)) {
        out = ApexJsMalloc(R->BodyLen + 1);
        if (out) { memcpy(out, R->Body, R->BodyLen); out[R->BodyLen] = 0; *Len = R->BodyLen; }
    }
    HttpFree(R);
    ExFreePool(R);
    return out;
}

static VOID PageWorker(PVOID Context)
{
    PAGELOAD *P = Context;
    PUCHAR body = NULL;
    ULONG len = 0;
    CHAR type[96] = "text/html";
    CHAR url[HTTP_URL_MAX];
    strcpy(url, P->Url);
    HTTP_RESPONSE *R = ExAllocatePoolZero(NonPagedPool, sizeof(HTTP_RESPONSE), 'pRbW');
    BOOLEAN ownBody = FALSE;                    /* body is R->Body */
    WCHAR fpath[260];

    if (!_strnicmp(url, "apex:", 5) || !_stricmp(url, "about:home")) {
        body = (PUCHAR)StartPage;
        len = sizeof(StartPage) - 1;
    } else if (!_stricmp(url, "about:blank")) {
        body = (PUCHAR)"<html><head><title>Blank page</title></head><body></body></html>";
        len = (ULONG)strlen((PCSTR)body);
    } else if (FilePath(url, fpath, ARRAYSIZE(fpath))) {
        PVOID d;
        ULONG n;
        if (NT_SUCCESS(IoReadWholeFile(fpath, &d, &n))) {
            body = d; len = n; ownBody = TRUE;
            if (R) { R->Body = d; R->BodyLen = n; }
            ULONG ul = (ULONG)strlen(url);
            if (ul > 4 && (!_stricmp(url + ul - 4, ".txt") || !_stricmp(url + ul - 4, ".ini") || !_stricmp(url + ul - 4, ".log"))) strcpy(type, "text/plain");
            else if (ul > 4 && (!_stricmp(url + ul - 4, ".png") || !_stricmp(url + ul - 4, ".jpg") || !_stricmp(url + ul - 4, ".gif") || !_stricmp(url + ul - 5, ".jpeg"))) strcpy(type, "image/");
        } else {
            body = (PUCHAR)BuildPage("Can't find the file", "Apex Browser can't find this file", "Check the name and try again.", url, &len);
            ownBody = 2;
        }
    } else if (R) {
        P->Resp = R;
        NTSTATUS st = HttpRequest(url, P->Post ? "POST" : NULL, P->Post ? "application/x-www-form-urlencoded" : NULL, P->Post, P->PostLen, R, &P->Cancel);
        P->Resp = NULL;
        if (P->Cancel) goto done;
        if (R->FinalUrl[0]) strcpy(url, R->FinalUrl);
        if (!NT_SUCCESS(st) || !R->Status) {
            PCSTR why = R->Error[0] ? R->Error : "The site didn't answer.";
            if (R->CertificateError)
                body = (PUCHAR)BuildPage("Security problem", "There's a problem with this site's security certificate", why,
                                         "The page wasn't opened, because someone could be pretending to be the site.", &len);
            else
                body = (PUCHAR)BuildPage("Can't reach this page", "Apex Browser can't reach this page", why,
                                         "Check the address, and that this computer is connected to a network (Control Panel, Network). "
                                         "Some sites need encryption Apex Browser doesn't have yet (TLS 1.3 only).", &len);
            ownBody = 2;
        } else {
            body = R->Body;
            len = R->BodyLen;
            ownBody = TRUE;
            if (R->ContentType[0]) strncpy(type, R->ContentType, sizeof(type) - 1);
            if (!body) { body = (PUCHAR)""; len = 0; ownBody = FALSE; }
        }
    }
    if (!body) goto done;

    /* what kind of thing came */
    PUCHAR html = body;
    ULONG hlen = len;
    PCHAR made = NULL;
    BOOLEAN image = !_strnicmp(type, "image/", 6);
    if (image) {
        CHAR esc[HTTP_URL_MAX + 200];
        _snprintf(esc, sizeof(esc), "<html><head><title>Picture</title></head><body style='margin:0;background:#222;text-align:center'>"
                  "<img src=\"%s\"></body></html>", url);
        made = ExAllocatePoolWithTag(NonPagedPool, strlen(esc) + 1, 'gPbW');
        if (made) { strcpy(made, esc); html = (PUCHAR)made; hlen = (ULONG)strlen(made); }
    } else if (!_strnicmp(type, "text/plain", 10) || !_strnicmp(type, "text/css", 8) || !_strnicmp(type, "application/json", 16) ||
               !_strnicmp(type, "text/javascript", 15) || !_strnicmp(type, "application/javascript", 22)) {
        ULONG el;
        PCHAR e = Escape((PCSTR)body, MIN(len, 4u << 20), &el);
        if (e) {
            made = ExAllocatePoolWithTag(NonPagedPool, el + 128, 'gPbW');
            if (made) {
                strcpy(made, "<html><body><pre style='white-space:pre-wrap'>");
                memcpy(made + strlen(made), e, el + 1);
                strcat(made, "</pre></body></html>");
                html = (PUCHAR)made;
                hlen = (ULONG)strlen(made);
            }
            ExFreePool(e);
        }
    } else if (_strnicmp(type, "text/html", 9) && _strnicmp(type, "application/xhtml", 17) && _strnicmp(type, "text/xml", 8) &&
               _strnicmp(type, "application/xml", 15) && len && body[0] != '<' && !(len > 3 && body[0] == 0xEF)) {
        CHAR msg[300];
        _snprintf(msg, sizeof(msg), "This is a file of type <b>%s</b> (%u KB), which Apex Browser can't show.", type, (ULONG)(len + 1023) / 1024);
        made = BuildPage("Can't show this file", "Apex Browser can't show this kind of file", msg, url, &hlen);
        if (made) html = (PUCHAR)made;
    }
    ULONGLONG t0 = KeQueryTickCount();
    BOOLEAN ours = made != NULL;            /* a page we made: no scripts */
    WDOC *D = WebParseHtml(url, type, html, hlen);
    DbgPrint("Web: %s: %u bytes, parsed in %u ms (%u nodes)\n", url, hlen, (ULONG)(KeQueryTickCount() - t0), D ? D->NodeCount : 0);
    if (made) ExFreePool(made);
    if (!D) goto done;
    D->Status = R ? R->Status : 200;
    D->ViewportWidth = P->Viewport;

    /* style sheets */
    WNODE *links[10];
    ULONG nl = WebStyleLinks(D, links, ARRAYSIZE(links));
    HTTP_RESPONSE *SR = ExAllocatePoolWithTag(NonPagedPool, sizeof(HTTP_RESPONSE), 'pRbW');
    for (ULONG i = 0; i < nl && SR && !P->Cancel; i++) {
        CHAR su[HTTP_URL_MAX];
        HttpResolveUrl(D->Url, WebAttr(links[i], "href"), su, sizeof(su));
        if (_strnicmp(su, "http", 4)) continue;
        if (NT_SUCCESS(HttpRequest(su, NULL, NULL, NULL, 0, SR, &P->Cancel)) && SR->Status == 200 && SR->Body && SR->BodyLen < (2u << 20)) {
            links[i]->Value = WebStrDup(&D->Arena, (PCSTR)SR->Body, SR->BodyLen);
            links[i]->ValueLen = SR->BodyLen;
        }
        HttpFree(SR);
    }
    if (SR) ExFreePool(SR);
    if (P->Cancel) { WebFreeDocument(D); goto done; }
    /* the page's scripts, before it's styled and shown */
    if (!image && !ours) WebJsRunScripts(D, FetchScript, P);
    if (P->Cancel) { WebFreeDocument(D); goto done; }
    t0 = KeQueryTickCount();
    WebComputeStyles(D);
    DbgPrint("Web: styled in %u ms (%u style sheets)\n", (ULONG)(KeQueryTickCount() - t0), nl);
    WebCollectImages(D);
    /* a picture opened on its own: we already have it */
    if (image && D->Images && ownBody == TRUE && R && R->Body) {
        D->Images->Data = R->Body;
        D->Images->DataLen = R->BodyLen;
        R->Body = NULL;
        ownBody = FALSE;
        D->Images->State = IMG_LOADING;
    }
    P->ImagesTotal = D->ImageCount;
    P->Doc = D;
    P->Phase = 1;

    /* the pictures */
    if (ownBody == 2) ExFreePool(body);
    ownBody = FALSE;
    if (R) HttpFree(R);
    for (WIMG *im = D->Images; im && !P->Cancel; im = im->Next) {
        if (im->State != IMG_WAITING) { P->ImagesDone++; continue; }
        if (!R) break;
        NTSTATUS st = HttpRequest(im->Url, NULL, NULL, NULL, 0, R, &P->Cancel);
        if (NT_SUCCESS(st) && R->Status == 200 && R->Body && R->BodyLen && R->BodyLen < (6u << 20)) {
            im->Data = R->Body;
            im->DataLen = R->BodyLen;
            R->Body = NULL;
            im->State = IMG_LOADING;          /* the desktop thread decodes it */
        } else im->State = IMG_FAILED;
        HttpFree(R);
        P->ImagesDone++;
        P->Phase = 2;
    }
done:
    if (ownBody == 2 && body) ExFreePool(body);
    if (R) { if (ownBody != 2) HttpFree(R); ExFreePool(R); }
    P->Phase = 3;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ------------------------------------------------------------ navigation */
static RECT PageRect(RECT c) { return (RECT){ c.left, c.top + BAR_H, c.right - SCROLL_W, c.bottom - STATUS_H }; }

static CHAR Fragment[128];
static WNODE *FindAnchor(WNODE *n, PCSTR Name);

static VOID SetTitle(VOID)
{
    if (Doc && Doc->Title[0] && strcmp(Doc->Title, "Apex Browser")) _snprintf(TitleBuf, sizeof(TitleBuf), "%s - Apex Browser", Doc->Title);
    else strcpy(TitleBuf, "Apex Browser");
    BrowserWindow.Title = TitleBuf;
    ShInvalidateTaskbar();
}

static VOID SetAddress(PCSTR Url)
{
    strncpy(AddressUrl, Url, sizeof(AddressUrl) - 1);
    AddressUrl[sizeof(AddressUrl) - 1] = 0;
    ShEditSet(&Address, !strcmp(Url, HOME_URL) ? "" : Url, FALSE);
}

static VOID RetireLoad(VOID)
{
    if (!Load) return;
    Load->Cancel = TRUE;
    if (Load->Resp) { }
    Load->Next = Retired;
    Retired = Load;
    Load = NULL;
}

/* free loads whose threads have finished */
static VOID Reap(VOID)
{
    for (PAGELOAD **pp = &Retired; *pp;) {
        PAGELOAD *p = *pp;
        if (p->Phase == 3) {
            *pp = p->Next;
            if (p->Doc && p->Doc != Doc) WebFreeDocument(p->Doc);
            if (p->Post) ExFreePool(p->Post);
            ExFreePool(p);
        } else pp = &p->Next;
    }
}

static VOID StartLoad(PCSTR Url, PCSTR Post, ULONG PostLen)
{
    RetireLoad();
    PAGELOAD *P = ExAllocatePoolZero(NonPagedPool, sizeof(PAGELOAD), 'dLbW');
    if (!P) return;
    strncpy(P->Url, Url, sizeof(P->Url) - 1);
    /* the #fragment is for us, not the server */
    PCHAR frag = _strnicmp(Url, "apex:", 5) ? strchr(P->Url, '#') : NULL;
    Fragment[0] = 0;
    if (frag) { strncpy(Fragment, frag + 1, sizeof(Fragment) - 1); *frag = 0; }
    if (Post) {
        P->Post = ExAllocatePoolWithTag(NonPagedPool, PostLen + 1, 'dLbW');
        if (P->Post) { memcpy(P->Post, Post, PostLen); P->PostLen = PostLen; }
    }
    RECT c = ShClientRect(&BrowserWindow);
    RECT pr = PageRect(c);
    P->Viewport = MAX(pr.right - pr.left, 320);
    Load = P;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, PageWorker, P, 9, "WebPage"))) {
        Load = NULL;
        ExFreePool(P);
        strcpy(Status, "Apex Browser couldn't start loading the page.");
        return;
    }
    _snprintf(Status, sizeof(Status), "Opening %s...", Url);
    DbgPrint("Web: [%u] start loading %s\n", (ULONG)KeQueryTickCount(), Url);
    RefreshAt = 0;
    ShInvalidateWindow(&BrowserWindow);
}

/* what was typed into an address */
static VOID Normalize(PCSTR In, PCHAR Out, ULONG Size)
{
    while (*In == ' ') In++;
    CHAR t[HTTP_URL_MAX];
    strncpy(t, In, sizeof(t) - 1);
    t[sizeof(t) - 1] = 0;
    ULONG n = (ULONG)strlen(t);
    while (n && t[n - 1] == ' ') t[--n] = 0;
    if (!n) { strncpy(Out, HOME_URL, Size); return; }
    if (strstr(t, "://") || !_strnicmp(t, "about:", 6) || !_strnicmp(t, "apex:", 5) || !_strnicmp(t, "file:", 5)) { strncpy(Out, t, Size - 1); Out[Size - 1] = 0; return; }
    /* C:\folder\page.html */
    if (n > 2 && t[1] == ':' && (t[2] == '\\' || t[2] == '/')) {
        _snprintf(Out, Size, "file:///%s", t);
        for (PCHAR p = Out; *p; p++) if (*p == '\\') *p = '/';
        return;
    }
    BOOLEAN space = strchr(t, ' ') != NULL, dot = strchr(t, '.') != NULL;
    if (space || !dot) {
        if (!_stricmp(t, "localhost") || !strncmp(t, "localhost:", 10)) { _snprintf(Out, Size, "http://%s/", t); return; }
        CHAR q[HTTP_URL_MAX];
        HttpUrlEncode(t, q, sizeof(q) - 64);
        _snprintf(Out, Size, "%s%s", SEARCH_URL, q);
        return;
    }
    _snprintf(Out, Size, "http://%s", t);
}

static VOID SaveScroll(VOID)
{
    if (HistPos >= 0 && HistPos < HistCount) History[HistPos].Scroll = ScrollY;
}

static VOID Navigate(PCSTR Url, PCSTR Post, ULONG PostLen)
{
    if (!History) History = ExAllocatePoolZero(NonPagedPool, sizeof(*History) * HISTORY, 'tsHW');
    if (!strncmp(Url, "javascript:", 11)) { strcpy(Status, "Apex Browser doesn't run JavaScript."); ShInvalidateWindow(&BrowserWindow); return; }
    if (!strncmp(Url, "mailto:", 7)) { _snprintf(Status, sizeof(Status), "E-mail: %s", Url + 7); ShInvalidateWindow(&BrowserWindow); return; }
    SaveScroll();
    if (History) {
        if (HistPos + 1 >= HISTORY) { memmove(&History[0], &History[1], sizeof(*History) * (HISTORY - 1)); HistPos--; }
        HistPos++;
        strncpy(History[HistPos].Url, Url, HTTP_URL_MAX - 1);
        History[HistPos].Scroll = 0;
        HistCount = HistPos + 1;
    }
    RestoreScroll = 0;
    SetAddress(Url);
    StartLoad(Url, Post, PostLen);
}

static VOID GoHistory(int Delta)
{
    int to = HistPos + Delta;
    if (!History || to < 0 || to >= HistCount) return;
    SaveScroll();
    HistPos = to;
    RestoreScroll = History[to].Scroll;
    SetAddress(History[to].Url);
    StartLoad(History[to].Url, NULL, 0);
}

static VOID Refresh(VOID)
{
    if (Load && Load->Phase < 3) {                  /* Stop */
        Load->Cancel = TRUE;
        strcpy(Status, "Stopped.");
        ShInvalidateWindow(&BrowserWindow);
        return;
    }
    RestoreScroll = ScrollY;
    StartLoad(AddressUrl[0] ? AddressUrl : HOME_URL, NULL, 0);
}

/* ------------------------------------------------------------ layout */
static VOID DoLayout(BOOLEAN KeepScroll)
{
    if (!Doc) return;
    RECT c = ShClientRect(&BrowserWindow);
    RECT pr = PageRect(c);
    LONG w = MAX(pr.right - pr.left, 200);
    ULONGLONG t0 = KeQueryTickCount();
    Doc->ViewportHeight = MAX(pr.bottom - pr.top, 200);
    WebLayout(Doc, &Lay, w);
    DbgPrint("Web: laid out in %u ms (%u items, %u px high)\n", (ULONG)(KeQueryTickCount() - t0), Lay.Count, Lay.Height);
    LayoutWidth = w;
    LONG vh = pr.bottom - pr.top;
    LONG maxs = MAX(Lay.Height - vh, 0);
    if (!KeepScroll) ScrollY = 0;
    ScrollY = CLAMP(ScrollY, 0, maxs);
    RelayoutPending = FALSE;
}

static VOID Adopt(PAGELOAD *P)
{
    WDOC *old = Doc;
    Doc = P->Doc;
    P->Adopted = TRUE;
    Focus = NULL;
    HotLink = HotNode = NULL;
    ScrollY = 0;
    /* the previous document belongs to a retired load, or to this window */
    BOOLEAN owned = FALSE;
    for (PAGELOAD *r = Retired; r; r = r->Next) if (r->Doc == old) owned = TRUE;
    if (old && !owned) WebFreeDocument(old);
    DoLayout(FALSE);
    if (RestoreScroll > 0) {
        RECT pr = PageRect(ShClientRect(&BrowserWindow));
        ScrollY = CLAMP(RestoreScroll, 0, MAX(Lay.Height - (pr.bottom - pr.top), 0));
    }
    RestoreScroll = -1;
    if (Fragment[0]) {
        WNODE *t = FindAnchor(Doc->Root, Fragment);
        if (t && t->Y) {
            RECT pr = PageRect(ShClientRect(&BrowserWindow));
            ScrollY = CLAMP(t->Y - 1 - 8, 0, MAX(Lay.Height - (pr.bottom - pr.top), 0));
        }
    }
    /* show the address we ended up at (after redirects) */
    if (strcmp(Doc->Url, AddressUrl) && strncmp(AddressUrl, "apex:", 5)) {
        SetAddress(Doc->Url);
        if (History && HistPos >= 0) strncpy(History[HistPos].Url, Doc->Url, HTTP_URL_MAX - 1);
    }
    if (Doc->RefreshDelay >= 0 && Doc->Refresh[0] && strcmp(Doc->Refresh, Doc->Url)) {
        strcpy(RefreshUrl, Doc->Refresh);
        RefreshAt = ShTicks() + (ULONGLONG)Doc->RefreshDelay * 1000 + 1;
    }
    SetTitle();
}

/* the old document goes with the load that made it (freed by Reap), unless it was the window's own */
static VOID FreeAll(VOID)
{
    RetireLoad();
    for (PAGELOAD *r = Retired; r; r = r->Next) if (r->Doc == Doc) Doc = NULL;
    if (Doc) WebFreeDocument(Doc);
    Doc = NULL;
    WebFreeLayout(&Lay);
}

/* ------------------------------------------------------------ pictures */
static BOOLEAN DecodeOne(VOID)
{
    if (!Doc) return FALSE;
    for (WIMG *im = Doc->Images; im; im = im->Next) {
        if (im->State != IMG_LOADING || !im->Data) continue;
        ApxImageInfo info;
        memset(&info, 0, sizeof(info));
        if (ShDecodePictureData(im->Data, im->DataLen, &info) && info.Width > 0 && info.Height > 0 &&
            (ULONGLONG)info.Width * info.Height <= 6000000ull) {
            im->Pixels = info.Pixels;
            im->Width = info.Width;
            im->Height = info.Height;
            if (info.Delays) ShCodecFree(info.Delays);
            im->State = IMG_READY;
        } else {
            ShFreePicture(&info);
            im->State = IMG_FAILED;
        }
        ExFreePool(im->Data);
        im->Data = NULL;
        return TRUE;
    }
    return FALSE;
}

/* ------------------------------------------------------------ forms */
static WNODE *FormOf(WNODE *n)
{
    for (WNODE *p = n; p; p = p->Parent) if (p->Tag == TAG_FORM) return p;
    return NULL;
}

static VOID EnsureValue(WNODE *n)
{
    if (n->Value && n->ValueCap > n->ValueLen + 1 && n->ValueCap >= 256) return;
    PCSTR v = n->Value ? n->Value : WebAttr(n, "value");
    ULONG vl = n->Value ? n->ValueLen : v ? (ULONG)strlen(v) : 0;
    ULONG cap = MAX(vl * 2 + 64, 1024u);
    PCHAR b = WebAlloc(&Doc->Arena, cap);
    if (!b) return;
    if (v) memcpy(b, v, vl);
    b[vl] = 0;
    n->Value = b;
    n->ValueLen = vl;
    n->ValueCap = cap;
}

typedef struct { PCHAR Buf; ULONG Len, Cap; } QBUF;

static VOID QAdd(QBUF *Q, PCSTR Name, PCSTR Value, ULONG ValueLen)
{
    if (!Name || !*Name) return;
    CHAR v[1024];
    ULONG vl = MIN(ValueLen, (ULONG)sizeof(v) - 1);
    memcpy(v, Value ? Value : "", vl);
    v[vl] = 0;
    CHAR en[256], ev[3072];
    HttpUrlEncode(Name, en, sizeof(en));
    HttpUrlEncode(v, ev, sizeof(ev));
    ULONG need = (ULONG)(strlen(en) + strlen(ev) + 2);
    if (Q->Len + need + 1 > Q->Cap) return;
    if (Q->Len) Q->Buf[Q->Len++] = '&';
    strcpy(Q->Buf + Q->Len, en); Q->Len += (ULONG)strlen(en);
    Q->Buf[Q->Len++] = '=';
    strcpy(Q->Buf + Q->Len, ev); Q->Len += (ULONG)strlen(ev);
}

static PCSTR OptionValue(WNODE *o)
{
    PCSTR v = WebAttr(o, "value");
    if (v) return v;
    for (WNODE *c = o->First; c; c = c->Next) if (c->Type == N_TEXT) return c->Text;
    return "";
}

static WNODE *Selected(WNODE *sel)
{
    WNODE *first = NULL, *pick = NULL;
    for (WNODE *c = sel->First; c; c = c->Next) {
        WNODE *o = c;
        if (o->Type != N_ELEMENT) continue;
        if (o->Tag == TAG_OPTION) {
            if (!first) first = o;
            if (o->Checked) return o;
            if (!pick && WebAttr(o, "selected")) pick = o;
        } else for (WNODE *d = o->First; d; d = d->Next) if (d->Type == N_ELEMENT && d->Tag == TAG_OPTION) {
            if (!first) first = d;
            if (d->Checked) return d;
            if (!pick && WebAttr(d, "selected")) pick = d;
        }
    }
    return pick ? pick : first;
}

static VOID CollectFields(WNODE *n, QBUF *Q, WNODE *Submitter)
{
    for (WNODE *c = n->First; c; c = c->Next) {
        if (c->Type != N_ELEMENT) continue;
        PCSTR name = WebAttr(c, "name");
        if (WebAttr(c, "disabled")) continue;
        if (c->Tag == TAG_INPUT) {
            PCSTR t = WebAttr(c, "type");
            if (!t) t = "text";
            if (!_stricmp(t, "checkbox") || !_stricmp(t, "radio")) {
                if (c->Checked) { PCSTR v = WebAttr(c, "value"); QAdd(Q, name, v ? v : "on", v ? (ULONG)strlen(v) : 2); }
            } else if (!_stricmp(t, "submit") || !_stricmp(t, "image")) {
                if (c == Submitter) {
                    PCSTR v = WebAttr(c, "value");
                    if (!_stricmp(t, "image")) {
                        CHAR nx[128];
                        if (name) { _snprintf(nx, sizeof(nx), "%s.x", name); QAdd(Q, nx, "1", 1); _snprintf(nx, sizeof(nx), "%s.y", name); QAdd(Q, nx, "1", 1); }
                    } else if (v) QAdd(Q, name, v, (ULONG)strlen(v));
                }
            } else if (!_stricmp(t, "button") || !_stricmp(t, "reset") || !_stricmp(t, "file")) {
            } else {
                PCSTR v = c->Value ? c->Value : WebAttr(c, "value");
                ULONG vl = c->Value ? c->ValueLen : v ? (ULONG)strlen(v) : 0;
                QAdd(Q, name, v, vl);
            }
        } else if (c->Tag == TAG_TEXTAREA) {
            QAdd(Q, name, c->Value ? c->Value : "", c->Value ? c->ValueLen : 0);
        } else if (c->Tag == TAG_SELECT) {
            WNODE *o = Selected(c);
            if (o) { PCSTR v = OptionValue(o); QAdd(Q, name, v, (ULONG)strlen(v)); }
        } else if (c->Tag == TAG_BUTTON) {
            if (c == Submitter) { PCSTR v = WebAttr(c, "value"); if (v) QAdd(Q, name, v, (ULONG)strlen(v)); }
        } else if (c->First) CollectFields(c, Q, Submitter);
    }
}

static VOID Submit(WNODE *Form, WNODE *Submitter)
{
    if (!Form || !Doc) return;
    if (!WebJsEvent(Doc, Form, "submit")) return;
    QBUF q;
    q.Cap = 16384;
    q.Len = 0;
    q.Buf = ExAllocatePoolWithTag(NonPagedPool, q.Cap, 'mFbW');
    if (!q.Buf) return;
    q.Buf[0] = 0;
    CollectFields(Form, &q, Submitter);
    q.Buf[q.Len] = 0;
    PCSTR action = Submitter ? WebAttr(Submitter, "formaction") : NULL;
    if (!action) action = WebAttr(Form, "action");
    CHAR url[HTTP_URL_MAX];
    HttpResolveUrl(Doc->Url, action && *action ? action : Doc->Url, url, sizeof(url));
    PCSTR method = WebAttr(Form, "method");
    if (method && !_stricmp(method, "post")) {
        Navigate(url, q.Buf, q.Len);
    } else {
        PCHAR h = strchr(url, '#');
        if (h) *h = 0;
        PCHAR qm = strchr(url, '?');
        if (qm) *qm = 0;
        ULONG ul = (ULONG)strlen(url);
        if (ul + q.Len + 2 < sizeof(url)) { url[ul] = '?'; memcpy(url + ul + 1, q.Buf, q.Len + 1); }
        Navigate(url, NULL, 0);
    }
    ExFreePool(q.Buf);
}

static VOID SetRadio(WNODE *n)
{
    PCSTR name = WebAttr(n, "name");
    WNODE *root = FormOf(n);
    if (!root) root = Doc->Body;
    if (name && root) {
        /* walk the form: uncheck the others in the group */
        WNODE *stack[64];
        int top = 0;
        WNODE *c = root->First;
        while (c) {
            if (c->Type == N_ELEMENT && c->Tag == TAG_INPUT) {
                PCSTR t = WebAttr(c, "type"), nm = WebAttr(c, "name");
                if (t && !_stricmp(t, "radio") && nm && !strcmp(nm, name)) c->Checked = FALSE;
            }
            if (c->First && top < 64) { stack[top++] = c; c = c->First; continue; }
            while (!c->Next && top) c = stack[--top];
            c = c->Next;
        }
    }
    n->Checked = TRUE;
}

/* ------------------------------------------------------------ painting */
static RECT ButtonRect(RECT c, int id)
{
    switch (id) {
    case BR_BACK: return MakeRect(c.left + 6, c.top + 6, 32, 30);
    case BR_FORWARD: return MakeRect(c.left + 40, c.top + 6, 32, 30);
    case BR_REFRESH: return MakeRect(c.left + 74, c.top + 6, 32, 30);
    case BR_HOME: return MakeRect(c.left + 108, c.top + 6, 32, 30);
    case BR_GO: return MakeRect(c.right - 44, c.top + 7, 38, 28);
    case BR_ADDRESS: return MakeRect(c.left + 148, c.top + 7, c.right - c.left - 148 - 50, 28);
    }
    return MakeRect(0, 0, 0, 0);
}

static VOID Glyph(PSURFACE s, RECT r, int id, BOOLEAN Enabled)
{
    ULONG col = Enabled ? RGB(40, 70, 120) : RGB(170, 175, 185);
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    switch (id) {
    case BR_BACK: case BR_FORWARD: {
        BOOLEAN back = id == BR_BACK;
        GdiFillRect(s, MakeRect(cx - 7, cy - 1, 14, 3), col);
        for (LONG i = 0; i < 7; i++) {
            LONG x = back ? cx - 7 + i : cx + 6 - i;
            GdiFillRect(s, MakeRect(x, cy - i, 2, 1), col);
            GdiFillRect(s, MakeRect(x, cy + 1 + i, 2, 1), col);
        }
        break;
    }
    case BR_REFRESH:
        if (Load && Load->Phase < 3) {               /* a stop cross */
            for (LONG i = -6; i <= 6; i++) {
                GdiFillRect(s, MakeRect(cx + i - 1, cy + i - 1, 3, 2), RGB(190, 50, 40));
                GdiFillRect(s, MakeRect(cx + i - 1, cy - i - 1, 3, 2), RGB(190, 50, 40));
            }
        } else {
            GdiRoundFrame(s, MakeRect(cx - 7, cy - 7, 15, 15), 7, col);
            GdiRoundFrame(s, MakeRect(cx - 6, cy - 6, 13, 13), 6, col);
            GdiFillRect(s, MakeRect(cx + 2, cy - 9, 7, 7), RGB(244, 246, 250));
            for (LONG i = 0; i < 4; i++) GdiFillRect(s, MakeRect(cx + 1 + i, cy - 8 + i, 7 - 2 * i, 1), col);
        }
        break;
    case BR_HOME:
        for (LONG i = 0; i < 8; i++) GdiFillRect(s, MakeRect(cx - i, cy - 7 + i, 2 * i + 1, 1), col);
        GdiFillRect(s, MakeRect(cx - 5, cy + 1, 11, 7), col);
        GdiFillRect(s, MakeRect(cx - 1, cy + 4, 3, 4), RGB(244, 246, 250));
        break;
    }
}

static VOID PaintScrollbar(PSURFACE s, RECT c)
{
    RECT pr = PageRect(c);
    RECT sb = { pr.right, pr.top, c.right, pr.bottom };
    GdiFillRect(s, sb, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(sb.left, sb.top, 1, sb.bottom - sb.top), RGB(222, 222, 222));
    LONG vh = pr.bottom - pr.top;
    if (Lay.Height <= vh) return;
    LONG th = MAX(30, vh * vh / Lay.Height);
    LONG ty = sb.top + (vh - th) * ScrollY / MAX(Lay.Height - vh, 1);
    GdiRoundRect(s, MakeRect(sb.left + 3, ty + 2, SCROLL_W - 6, th - 4), 4, RGB(192, 192, 192), RGB(182, 182, 182));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip;
    /* the toolbar */
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, BAR_H), RGB(250, 251, 253), RGB(232, 236, 243));
    GdiFillRect(s, MakeRect(c.left, c.top + BAR_H - 1, c.right - c.left, 1), RGB(200, 205, 214));
    static const int ids[] = { BR_BACK, BR_FORWARD, BR_REFRESH, BR_HOME };
    for (ULONG i = 0; i < ARRAYSIZE(ids); i++) {
        RECT r = ButtonRect(c, ids[i]);
        BOOLEAN en = ids[i] == BR_BACK ? HistPos > 0 : ids[i] == BR_FORWARD ? HistPos + 1 < HistCount : TRUE;
        if (en && (w->Hot == ids[i])) GdiRoundRect(s, r, 4, w->Pressed == ids[i] ? RGB(200, 220, 245) : RGB(225, 236, 250), w->Pressed == ids[i] ? RGB(190, 212, 240) : RGB(212, 228, 248));
        Glyph(s, r, ids[i], en);
    }
    ShEditPaint(s, ButtonRect(c, BR_ADDRESS), &Address, AddressFocus && ShIsActive(w), CaretOn);
    RECT g = ButtonRect(c, BR_GO);
    ShDrawFlatButton(s, g, "Go", w->Hot == BR_GO, w->Pressed == BR_GO, TRUE);

    /* the page */
    RECT pr = PageRect(c), pc;
    if (IntersectRect(&pc, &clip, &pr)) {
        GdiSetClip(s, &pc);
        if (Doc) WebPaint(&Lay, s, pr, ScrollY, Focus, CaretOn && !AddressFocus && ShIsActive(w), HotLink ? HotLink : HotNode);
        else {
            GdiFillRect(s, pr, RGB(255, 255, 255));
            FontDraw(s, Apxw.FontUi, pr.left + 20, pr.top + 30, "Opening the page...", RGB(110, 110, 110));
        }
        GdiSetClip(s, &clip);
    }
    PaintScrollbar(s, c);

    /* the status bar */
    RECT sb = MakeRect(c.left, c.bottom - STATUS_H, c.right - c.left, STATUS_H);
    GdiFillRect(s, sb, RGB(240, 242, 246));
    GdiFillRect(s, MakeRect(sb.left, sb.top, sb.right - sb.left, 1), RGB(205, 209, 216));
    CHAR t[400];
    if (HotLink) {
        CHAR u[HTTP_URL_MAX];
        PCSTR href = WebAttr(HotLink, "href");
        HttpResolveUrl(Doc ? Doc->Url : "", href ? href : "", u, sizeof(u));
        strncpy(t, u, sizeof(t) - 1);
        t[sizeof(t) - 1] = 0;
    } else if (Load && Load->Phase == 0) {
        ULONG b = Load->Resp ? Load->Resp->Progress : 0;
        if (b) _snprintf(t, sizeof(t), "Opening page... %u KB", (b + 1023) / 1024);
        else strcpy(t, Status);
    } else if (Load && Load->Phase < 3 && Load->ImagesTotal) {
        _snprintf(t, sizeof(t), "Downloading pictures (%u of %u)...", Load->ImagesDone + 1 > Load->ImagesTotal ? Load->ImagesTotal : Load->ImagesDone + 1, Load->ImagesTotal);
    } else strcpy(t, Status);
    FontDrawFit(s, Apxw.FontSmall, sb.left + 8, sb.top + 16, t, RGB(60, 64, 72), sb.right - sb.left - 140);
    BOOLEAN secure = !_strnicmp(AddressUrl, "https:", 6) && Doc;
    PCSTR zone = secure ? "Secure (TLS)" : !_strnicmp(AddressUrl, "http:", 5) ? "Internet" : "Apex Browser";
    LONG zw = FontMeasure(Apxw.FontSmall, zone);
    if (secure) {
        LONG lx = sb.right - zw - 26, ly = sb.top + 6;
        GdiRoundFrame(s, MakeRect(lx + 2, ly, 7, 8), 3, RGB(170, 130, 30));
        GdiFillRect(s, MakeRect(lx, ly + 5, 11, 8), RGB(210, 165, 40));
    }
    FontDraw(s, Apxw.FontSmall, sb.right - zw - 10, sb.top + 16, zone, RGB(80, 86, 96));
}

/* ------------------------------------------------------------ input */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    static const int ids[] = { BR_BACK, BR_FORWARD, BR_REFRESH, BR_HOME, BR_ADDRESS, BR_GO };
    for (ULONG i = 0; i < ARRAYSIZE(ids); i++) { RECT r = ButtonRect(c, ids[i]); if (PtInRect(&r, x, y)) return ids[i]; }
    RECT pr = PageRect(c);
    if (PtInRect(&pr, x, y)) return BR_PAGE;
    RECT sb = { pr.right, pr.top, c.right, pr.bottom };
    if (PtInRect(&sb, x, y)) return BR_SCROLL;
    return 0;
}

static VOID ScrollTo(LONG y)
{
    RECT pr = PageRect(ShClientRect(&BrowserWindow));
    LONG maxs = MAX(Lay.Height - (pr.bottom - pr.top), 0);
    y = CLAMP(y, 0, maxs);
    if (y == ScrollY) return;
    ScrollY = y;
    ShInvalidateWindow(&BrowserWindow);
}

static VOID GoAddress(VOID)
{
    CHAR u[HTTP_URL_MAX];
    /* the box may hold a shortened copy of a long address that wasn't changed */
    if (!strncmp(AddressUrl, Address.Text, strlen(Address.Text)) && strlen(Address.Text) == sizeof(Address.Text) - 1) strcpy(u, AddressUrl);
    else Normalize(Address.Text, u, sizeof(u));
    AddressFocus = FALSE;
    Navigate(u, NULL, 0);
}

static WNODE *MenuOptions[40];

/* a <select>: its options as a menu (MenuOptions holds them) */
static VOID OpenSelect(PSHWINDOW w, WNODE *sel, LONG x, LONG y)
{
    static SH_MENU_ITEM items[40];
    ULONG n = 0;
    WNODE *cur = Selected(sel);
    for (; n < 40 && MenuOptions[n]; n++) {
        WNODE *o = MenuOptions[n];
        PCSTR t = "";
        for (WNODE *tx = o->First; tx; tx = tx->Next) if (tx->Type == N_TEXT) { t = tx->Text; break; }
        while (*t == ' ' || *t == '\n') t++;
        items[n] = (SH_MENU_ITEM){ t, 100 + (int)n };
        items[n].Checked = o == cur;
        items[n].Radio = TRUE;
    }
    if (!n) return;
    MenuSelect = sel;
    ShShowPopupMenu(w, items, n, x, y);
}

/* the element with id= (or <a name=>) for a #fragment */
static WNODE *FindAnchor(WNODE *n, PCSTR Name)
{
    WNODE *stack[128];
    int top = 0;
    while (n) {
        if (n->Type == N_ELEMENT) {
            if (n->Id && !strcmp(n->Id, Name)) return n;
            if (n->Tag == TAG_A) { PCSTR nm = WebAttr(n, "name"); if (nm && !strcmp(nm, Name)) return n; }
            if (n->First && top < 128) { stack[top++] = n; n = n->First; continue; }
        }
        while (!n->Next && top) n = stack[--top];
        n = n->Next;
    }
    return NULL;
}

/* after scripts ran: restyle and lay out what they changed, go where they asked, show their alerts */
static VOID AlertDone(PVOID Ctx, int Button) { UNREFERENCED_PARAMETER(Ctx); UNREFERENCED_PARAMETER(Button); }
static VOID ScriptsChanged(VOID)
{
    if (!Doc) return;
    if (WebJsTakeDirty(Doc)) {
        WebComputeStyles(Doc);
        DoLayout(TRUE);
        SetTitle();
        ShInvalidateWindow(&BrowserWindow);
    }
    static CHAR text[512];
    if (WebJsTakeAlert(Doc, text, sizeof(text))) {
        static PCSTR const ok[] = { "OK" };
        ShMessageBox(&BrowserWindow, "Message from the page", text, MB_ICON_INFO, ok, 1, 0, 0, AlertDone, NULL);
    }
    CHAR u[HTTP_URL_MAX];
    if (WebJsTakeNavigation(Doc, u, sizeof(u))) Navigate(u, NULL, 0);
}

static VOID ClickPage(PSHWINDOW w, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    RECT pr = PageRect(c);
    AddressFocus = FALSE;
    if (!Doc) return;
    DITEM *it = WebHitTest(&Lay, x - pr.left, y - pr.top + ScrollY);
    WNODE *prevFocus = Focus;
    Focus = NULL;
    /* the page's scripts see the click first */
    if (it && Doc->Js) {
        WNODE *target = it->Node ? it->Node : it->Elem ? it->Elem : it->Link;
        if (target) {
            if (it->Kind == DI_CHECK) {
                PCSTR t = WebAttr(target, "type");
                if (t && !_stricmp(t, "radio")) SetRadio(target); else target->Checked = !target->Checked;
            }
            BOOLEAN go = WebJsEvent(Doc, target, "click");
            if (it->Kind == DI_CHECK) { WebJsEvent(Doc, target, "change"); ScriptsChanged(); ShInvalidateWindow(w); return; }
            ScriptsChanged();
            if (!go) { ShInvalidateWindow(w); return; }
            /* the click may have rebuilt the page under the pointer */
            it = WebHitTest(&Lay, x - pr.left, y - pr.top + ScrollY);
            if (!it) { ShInvalidateWindow(w); return; }
        }
    }
    if (it && it->Node && (it->Kind == DI_INPUT || it->Kind == DI_BUTTON || it->Kind == DI_CHECK || it->Kind == DI_IMAGE)) {
        WNODE *n = it->Node;
        if (it->Kind == DI_INPUT) { Focus = n; EnsureValue(n); CaretOn = TRUE; CaretAt = ShTicks(); }
        else if (it->Kind == DI_CHECK) {
            PCSTR t = WebAttr(n, "type");
            if (t && !_stricmp(t, "radio")) SetRadio(n); else n->Checked = !n->Checked;
        } else if (n->Tag == TAG_SELECT) {
            /* the options, as a menu */
            ULONG k = 0;
            memset(MenuOptions, 0, sizeof(MenuOptions));
            for (WNODE *o = n->First; o && k < 40; o = o->Next) {
                if (o->Type == N_ELEMENT && o->Tag == TAG_OPTION) MenuOptions[k++] = o;
                else if (o->Type == N_ELEMENT) for (WNODE *d = o->First; d && k < 40; d = d->Next) if (d->Type == N_ELEMENT && d->Tag == TAG_OPTION) MenuOptions[k++] = d;
            }
            OpenSelect(w, n, x, y);
        } else {
            PCSTR t = n->Tag == TAG_INPUT ? WebAttr(n, "type") : WebAttr(n, "type");
            BOOLEAN submit = n->Tag == TAG_BUTTON ? !t || !_stricmp(t, "submit") : t && (!_stricmp(t, "submit") || !_stricmp(t, "image"));
            if (t && !_stricmp(t, "reset")) { }
            else if (submit) { Submit(FormOf(n), n); return; }
            else if (it->Link) goto link;
        }
        ShInvalidateWindow(w);
        return;
    }
    if (it && it->Link) {
link:   {
            PCSTR href = WebAttr(it->Link, "href");
            if (!href) return;
            while (*href == ' ') href++;
            if (href[0] == '#') {
                /* a place on this page */
                if (!href[1] || !_stricmp(href, "#top")) { ScrollTo(0); return; }
                WNODE *t = FindAnchor(Doc->Root, href + 1);
                if (t && t->Y) ScrollTo(t->Y - 1 - 8);
                return;
            }
            CHAR u[HTTP_URL_MAX];
            HttpResolveUrl(Doc->Url, href, u, sizeof(u));
            PCSTR hash = strchr(href, '#');
            if (hash && hash[1] && !strcmp(u, Doc->Url)) {         /* this page, another place */
                WNODE *t = FindAnchor(Doc->Root, hash + 1);
                if (t && t->Y) { ScrollTo(t->Y - 1 - 8); return; }
            }
            ShPlaySound(SND_NAVIGATE);
            Navigate(u, NULL, 0);
        }
        return;
    }
    if (prevFocus) ShInvalidateWindow(w);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    switch (id) {
    case BR_BACK: GoHistory(-1); break;
    case BR_FORWARD: GoHistory(1); break;
    case BR_REFRESH: Refresh(); break;
    case BR_HOME: Navigate(HOME_URL, NULL, 0); break;
    case BR_GO: GoAddress(); break;
    case BR_ADDRESS:
        if (!AddressFocus) { AddressFocus = TRUE; Focus = NULL; Address.AllSelected = TRUE; Address.Caret = Address.Len; }
        else ShEditClick(&Address, ButtonRect(c, BR_ADDRESS), x);
        if (Dbl) { Address.AllSelected = TRUE; Address.Caret = Address.Len; }
        CaretOn = TRUE;
        break;
    case BR_PAGE: ClickPage(w, x, y, Dbl); return;
    case BR_SCROLL: {
        RECT pr = PageRect(c);
        LONG vh = pr.bottom - pr.top;
        LONG th = MAX(30, Lay.Height ? vh * vh / Lay.Height : vh);
        LONG ty = pr.top + (vh - th) * ScrollY / MAX(Lay.Height - vh, 1);
        if (y < ty) ScrollTo(ScrollY - vh + 40);
        else if (y > ty + th) ScrollTo(ScrollY + vh - 40);
        break;
    }
    }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(x);
    if (id != BR_SCROLL) return;
    RECT pr = PageRect(ShClientRect(w));
    LONG vh = pr.bottom - pr.top;
    if (Phase == DRAG_BEGIN) { DragY0 = y; DragScroll0 = ScrollY; return; }
    LONG th = MAX(30, Lay.Height ? vh * vh / Lay.Height : vh);
    LONG range = MAX(vh - th, 1);
    ScrollTo(DragScroll0 + (y - DragY0) * MAX(Lay.Height - vh, 0) / range);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    UNREFERENCED_PARAMETER(w);
    ScrollTo(ScrollY - Delta * 48);
}

static VOID FieldKey(PKEY_EVENT k)
{
    WNODE *n = Focus;
    EnsureValue(n);
    if (!n->Value) return;
    BOOLEAN multi = n->Tag == TAG_TEXTAREA;
    if (k->Ctrl && (k->Code == 0x2F)) {             /* Ctrl+V */
        ULONG cl;
        PCSTR t = ShGetClipboardText(&cl);
        for (ULONG i = 0; t && i < cl && n->ValueLen + 2 < n->ValueCap; i++)
            if (t[i] != '\r' && (multi || t[i] != '\n')) n->Value[n->ValueLen++] = t[i];
        n->Value[n->ValueLen] = 0;
        return;
    }
    if (k->Ch == '\b') {
        if (n->ValueLen) {
            do n->ValueLen--; while (n->ValueLen && ((UCHAR)n->Value[n->ValueLen] & 0xC0) == 0x80);
            n->Value[n->ValueLen] = 0;
        }
        return;
    }
    if (k->Ch == '\n') {
        if (multi && n->ValueLen + 2 < n->ValueCap) { n->Value[n->ValueLen++] = '\n'; n->Value[n->ValueLen] = 0; return; }
        if (!multi) Submit(FormOf(n), NULL);
        return;
    }
    if (k->Ch == '\t') return;
    if ((UCHAR)k->Ch >= 32 && n->ValueLen + 2 < n->ValueCap) {
        n->Value[n->ValueLen++] = k->Ch;
        n->Value[n->ValueLen] = 0;
    }
    if (Doc && Doc->Js) { WebJsEvent(Doc, n, "input"); ScriptsChanged(); }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    RECT pr = PageRect(ShClientRect(w));
    LONG vh = pr.bottom - pr.top;
    /* keys that work everywhere */
    if (k->Code == 0x3F) { Refresh(); ShInvalidateWindow(w); return; }                          /* F5 */
    if (k->Alt && k->Code == 0x4B) { GoHistory(-1); return; }                                    /* Alt+Left */
    if (k->Alt && k->Code == 0x4D) { GoHistory(1); return; }                                     /* Alt+Right */
    if ((k->Ctrl && k->Code == 0x26) || (k->Alt && k->Code == 0x20) || (k->Code == 0x3E && !k->Ctrl)) {   /* Ctrl+L, Alt+D, F4 */
        AddressFocus = TRUE;
        Focus = NULL;
        Address.AllSelected = TRUE;
        Address.Caret = Address.Len;
        ShInvalidateWindow(w);
        return;
    }
    if (k->Code == 0x01 && Load && Load->Phase < 3) { Load->Cancel = TRUE; strcpy(Status, "Stopped."); ShInvalidateWindow(w); return; }
    if (AddressFocus) {
        if (k->Ch == '\n') { GoAddress(); return; }
        if (k->Code == 0x01) { AddressFocus = FALSE; SetAddress(AddressUrl); ShInvalidateWindow(w); return; }
        if (ShEditKey(&Address, k)) { CaretOn = TRUE; CaretAt = ShTicks(); }
        ShInvalidateWindow(w);
        return;
    }
    if (Focus) {
        if (k->Code == 0x01) { Focus = NULL; ShInvalidateWindow(w); return; }
        FieldKey(k);
        CaretOn = TRUE;
        CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    switch (k->Code) {
    case 0x48: ScrollTo(ScrollY - 40); break;                   /* Up */
    case 0x50: ScrollTo(ScrollY + 40); break;                   /* Down */
    case 0x49: ScrollTo(ScrollY - vh + 40); break;              /* Page Up */
    case 0x51: case 0x39: ScrollTo(ScrollY + (k->Shift ? -(vh - 40) : vh - 40)); break;   /* Page Down, Space */
    case 0x47: ScrollTo(0); break;                              /* Home */
    case 0x4F: ScrollTo(Lay.Height); break;                     /* End */
    case 0x0E: GoHistory(k->Shift ? 1 : -1); break;             /* Backspace */
    }
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= 100 && Cmd < 140 && MenuSelect) {
        WNODE *o = MenuOptions[Cmd - 100];
        if (o) {
            for (int i = 0; i < 40; i++) if (MenuOptions[i]) MenuOptions[i]->Checked = FALSE;
            o->Checked = TRUE;
            DoLayout(TRUE);
        }
        MenuSelect = NULL;
        ShInvalidateWindow(w);
    }
}

static VOID Tick(PSHWINDOW w)
{
    Reap();
    BOOLEAN dirty = FALSE;
    if (Load && Load->Phase >= 1 && !Load->Adopted && Load->Doc) {
        Adopt(Load);
        ScriptsChanged();
        if (Load->Phase == 3) strcpy(Status, "Done");
        dirty = TRUE;
    }
    if (Load && Load->Phase == 3 && !Load->Adopted && !Load->Doc && !Load->Cancel) {
        strcpy(Status, "The page couldn't be opened.");
        Load->Adopted = TRUE;
        dirty = TRUE;
    }
    static LONG lastPhase = -1;
    LONG ph = Load ? Load->Phase : -1;
    if (ph != lastPhase) {
        lastPhase = ph;
        if (ph == 3) {
            if (Load && Load->Cancel) strcpy(Status, "Stopped.");
            else if (Doc && Doc->Status >= 400) _snprintf(Status, sizeof(Status), "Done (the site said %u)", Doc->Status);
            else strcpy(Status, "Done");
        }
        dirty = TRUE;
    }
    if (Load && Load->Phase < 3) {
        static ULONGLONG last;
        if (ShTicks() - last > 300) { last = ShTicks(); ShInvalidate(MakeRect(w->Rect.left, w->Rect.bottom - STATUS_H - FRAME, w->Rect.right - w->Rect.left, STATUS_H + FRAME)); }
    }
    /* the page's timers */
    if (Doc && Doc->Js && Load && Load->Adopted) {
        if (WebJsTick(Doc)) dirty = TRUE;
        ScriptsChanged();
    } else if (Doc && Doc->Js && !Load) { WebJsTick(Doc); ScriptsChanged(); }
    /* pictures */
    if (DecodeOne()) { RelayoutPending = TRUE; if (!RelayoutAt) RelayoutAt = ShTicks() + 250; }
    if (RelayoutPending && ShTicks() >= RelayoutAt) {
        RelayoutAt = 0;
        DoLayout(TRUE);
        dirty = TRUE;
    }
    /* the window was resized */
    if (Doc) {
        RECT pr = PageRect(ShClientRect(w));
        if (pr.right - pr.left != LayoutWidth && pr.right - pr.left > 0) { DoLayout(TRUE); dirty = TRUE; }
    }
    /* <meta http-equiv=refresh> */
    if (RefreshAt && ShTicks() >= RefreshAt) {
        RefreshAt = 0;
        if (History && HistPos >= 0) HistPos--;      /* the redirecting page doesn't stay in the history */
        Navigate(RefreshUrl, NULL, 0);
    }
    /* what the mouse is over */
    if (Doc && ShIsActive(w)) {
        RECT c = ShClientRect(w);
        RECT pr = PageRect(c);
        WNODE *hl = NULL, *hn = NULL;
        if (PtInRect(&pr, ShMouseX, ShMouseY)) {
            DITEM *it = WebHitTest(&Lay, ShMouseX - pr.left, ShMouseY - pr.top + ScrollY);
            if (it) { hl = it->Link; if (it->Kind == DI_BUTTON) hn = it->Node; }
        }
        if (hl != HotLink || hn != HotNode) { HotLink = hl; HotNode = hn; dirty = TRUE; }
    }
    /* the caret */
    if ((AddressFocus || Focus) && ShTicks() - CaretAt > 530) {
        CaretAt = ShTicks();
        CaretOn = !CaretOn;
        if (AddressFocus) ShInvalidate(ButtonRect(ShClientRect(w), BR_ADDRESS));
        else dirty = TRUE;
    }
    if (dirty) ShInvalidateWindow(w);
}

static CHAR PendingUrl[HTTP_URL_MAX];

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (PendingUrl[0]) { CHAR u[HTTP_URL_MAX]; strcpy(u, PendingUrl); PendingUrl[0] = 0; Navigate(u, NULL, 0); }
    else if (!Doc && !Load) Navigate(HOME_URL, NULL, 0);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    FreeAll();
    HistCount = 0;
    HistPos = -1;
    Focus = NULL;
    HotLink = HotNode = NULL;
    AddressUrl[0] = 0;
    ShEditSet(&Address, "", FALSE);
    SetTitle();
    return TRUE;
}

/* "iexplore http://..." from Run, or a .html file from Computer */
VOID BrowserOpenUrl(PCSTR Url)
{
    CHAR u[HTTP_URL_MAX];
    Normalize(Url, u, sizeof(u));
    if (!BrowserWindow.Open) {
        strcpy(PendingUrl, u);
        ShOpenWindow(&BrowserWindow);
        if (!PendingUrl[0]) { ShBringToFront(&BrowserWindow); return; }
        PendingUrl[0] = 0;
    }
    ShBringToFront(&BrowserWindow);
    Navigate(u, NULL, 0);
}

VOID BrowserOpenFile(PCWSTR Path)
{
    CHAR p[300], u[400];
    ShUtf16ToUtf8(p, sizeof(p), Path, (ULONG)wcslen(Path));
    for (PCHAR c = p; *c; c++) if (*c == '\\') *c = '/';
    _snprintf(u, sizeof(u), "file:///%s", p);
    BrowserOpenUrl(u);
}

VOID BrowserInitialize(VOID)
{
    SHWINDOW *w = &BrowserWindow;
    strcpy(TitleBuf, "Apex Browser");
    w->Title = TitleBuf;
    w->Icon = ShIcons.Browser16;
    w->Rect = MakeRect(70, 20, 880 + 2 * FRAME, 640 + TITLE_H + FRAME);
    w->MinW = 480;
    w->MinH = 320;
    w->Paint = Paint;
    w->NoDarkFilter = TRUE;              /* draws its own colours (dark mode leaves it, Milestone 27) */
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Wheel = Wheel;
    w->Key = Key;
    w->Tick = Tick;
    w->MenuCommand = MenuCommand;
    w->Opened = Opened;
    w->QueryClose = QueryClose;
    strcpy(Status, "Done");
}
