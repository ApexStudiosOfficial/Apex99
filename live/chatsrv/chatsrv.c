/*
 * chatsrv.c - Apex Chat Server (CHATSRV.EXE, Apex Live), Milestone 32. Run it on one computer
 * and Apex Chat everywhere else can sign on to it with a screen name and password: everyone
 * signed on sees everyone else, and messages for someone who's away wait for them.
 *
 * The window shows who's on, the screen names it knows, and what's happened; Start and Stop;
 * whether new screen names may be made. Screen names and waiting messages are kept in
 * Documents\Apex Live\Chat Server. On the local network it answers Apex Chat's "who's here?"
 * so Sign On can offer it. Protocol: live/common/chatproto.h.
 */
#include "lv.h"
#include "chatproto.h"

static int SrvAtoi(PCSTR s) { int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return v; }

static LV_SETTINGS Set;
static CHAR ServerName[64];
static BOOLEAN AllowNew = TRUE, Started;
static volatile BOOLEAN Going;
static PNET_LISTENER Listener;
static FAST_MUTEX Lock;                       /* everything below */
static WCHAR Folder[260];
static PAPXIMAGE Icon, IconSmall;

/* ---------------------------------------------------------------- screen names */
#define MAX_ACCOUNTS 256
typedef struct { CHAR Name[32]; CHAR Hash[17]; } ACCOUNT;
static ACCOUNT Accounts[MAX_ACCOUNTS];
static ULONG AccountCount;

static VOID PathOf(PCWSTR File, PWCHAR Out) { _snwprintf(Out, 260, L"%s\\%s", Folder, File); }

static VOID LoadAccounts(VOID)
{
    WCHAR p[260];
    PathOf(L"accounts.txt", p);
    AccountCount = 0;
    OFC_LINES lines;
    if (!OfcLinesOpen(&lines, p)) return;
    PCHAR l;
    while ((l = OfcNextLine(&lines)) && AccountCount < MAX_ACCOUNTS) {
        char *f[2];
        if (ChatFields(l, f, 2) == 2 && strlen(f[1]) == 16) {
            strncpy(Accounts[AccountCount].Name, f[0], 31);
            strcpy(Accounts[AccountCount].Hash, f[1]);
            AccountCount++;
        }
    }
    OfcLinesClose(&lines);
}

static VOID SaveAccounts(VOID)
{
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < AccountCount; i++) {
        CHAR l[96];
        ChatLine(l, sizeof(l), Accounts[i].Name, Accounts[i].Hash, NULL);
        OfcPuts(&b, l);
    }
    WCHAR p[260];
    PathOf(L"accounts.txt", p);
    LvWriteFile(p, &b);
    OfcBufFree(&b);
}

static ACCOUNT *FindAccount(PCSTR Name)
{
    for (ULONG i = 0; i < AccountCount; i++) if (!_stricmp(Accounts[i].Name, Name)) return &Accounts[i];
    return NULL;
}

/* ---------------------------------------------------------------- waiting messages */
#define MAX_HELD 200
typedef struct { CHAR To[32], From[32], When[24]; PCHAR Text; } HELD;
static HELD Held[MAX_HELD];
static ULONG WaitingCount;

static VOID SaveWaiting(VOID)
{
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < WaitingCount; i++) {
        CHAR l[CHAT_MAX_LINE + 128];
        ChatLine(l, sizeof(l), Held[i].To, Held[i].From, Held[i].When, Held[i].Text, NULL);
        OfcPuts(&b, l);
    }
    WCHAR p[260];
    PathOf(L"waiting.txt", p);
    LvWriteFile(p, &b);
    OfcBufFree(&b);
}

static VOID LoadWaiting(VOID)
{
    WCHAR p[260];
    PathOf(L"waiting.txt", p);
    WaitingCount = 0;
    OFC_LINES lines;
    if (!OfcLinesOpen(&lines, p)) return;
    PCHAR l;
    while ((l = OfcNextLine(&lines)) && WaitingCount < MAX_HELD) {
        char *f[4];
        if (ChatFields(l, f, 4) == 4) {
            HELD *w = &Held[WaitingCount];
            strncpy(w->To, f[0], 31); strncpy(w->From, f[1], 31); strncpy(w->When, f[2], 23);
            if ((w->Text = OfcStrDup(f[3]))) WaitingCount++;
        }
    }
    OfcLinesClose(&lines);
}

/* ---------------------------------------------------------------- what's happened */
#define LOG_LINES 120
static CHAR Log[LOG_LINES][120];
static ULONG LogCount;
static volatile BOOLEAN Changed;

static VOID Stamp(PCHAR Out, ULONG Size)
{
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) { strncpy(Out, "earlier", Size); return; }
    _snprintf(Out, Size, "%u/%u %u:%02u %s", t.Month, t.Day, t.Hour % 12 ? t.Hour % 12 : 12, t.Minute, t.Hour < 12 ? "AM" : "PM");
}

static VOID Note(PCSTR Fmt, ...)                 /* with Lock held */
{
    if (LogCount == LOG_LINES) { memmove(Log, Log + 1, sizeof(Log[0]) * (LOG_LINES - 1)); LogCount--; }
    CHAR when[24];
    Stamp(when, sizeof(when));
    ULONG n = (ULONG)_snprintf(Log[LogCount], sizeof(Log[0]), "%s  ", when);
    va_list ap;
    va_start(ap, Fmt);
    _vsnprintf(Log[LogCount] + n, sizeof(Log[0]) - n, Fmt, ap);
    va_end(ap);
    Log[LogCount][sizeof(Log[0]) - 1] = 0;
    LogCount++;
    Changed = TRUE;
}

/* ---------------------------------------------------------------- who's on */
#define MAX_CLIENTS 32
typedef struct {
    BOOLEAN Used, SignedOn;
    PNET_SOCKET S;
    ULONG Addr;
    CHAR Name[32], Status[8], Away[200];
    FAST_MUTEX SendLock;
} CLIENT;
static CLIENT Clients[MAX_CLIENTS];

static VOID SendTo(CLIENT *c, PCSTR Line)
{
    ExAcquireFastMutex(&c->SendLock);
    if (c->S) NetTcpSend(c->S, Line, (ULONG)strlen(Line), 3000);
    ExReleaseFastMutex(&c->SendLock);
}

/* to everyone on but Except (Lock held: the sends are short) */
static VOID Tell(CLIENT *Except, PCSTR Line)
{
    for (int i = 0; i < MAX_CLIENTS; i++)
        if (Clients[i].Used && Clients[i].SignedOn && &Clients[i] != Except) SendTo(&Clients[i], Line);
}

static CLIENT *Online(PCSTR Name)
{
    for (int i = 0; i < MAX_CLIENTS; i++) if (Clients[i].Used && Clients[i].SignedOn && !_stricmp(Clients[i].Name, Name)) return &Clients[i];
    return NULL;
}

static VOID BuddyLine(CLIENT *c, PCHAR Out, ULONG Size) { ChatLine(Out, Size, "BUDDY", c->Name, c->Status, c->Away, NULL); }

static VOID Line(CLIENT *c, PCHAR l)
{
    char *f[4];
    int k = ChatFields(l, f, 4);
    if (k < 1) return;
    CHAR o[CHAT_MAX_LINE + 128];
    ExAcquireFastMutex(&Lock);
    if (!c->SignedOn) {
        if ((strcmp(f[0], "LOGIN") && strcmp(f[0], "REGISTER")) || k < 3 || !f[1][0] || strlen(f[1]) > 30) {
            ExReleaseFastMutex(&Lock);
            SendTo(c, "ERR\tSign on first.\n");
            return;
        }
        ACCOUNT *a = FindAccount(f[1]);
        PCSTR err = NULL;
        if (!strcmp(f[0], "REGISTER")) {
            if (a) err = "That screen name is taken. Pick another, or sign on with its password.";
            else if (!AllowNew) err = "This server isn't taking new screen names. Ask whoever runs it to make one for you.";
            else if (AccountCount >= MAX_ACCOUNTS) err = "This server has as many screen names as it can keep.";
            else {
                a = &Accounts[AccountCount++];
                strncpy(a->Name, f[1], 31);
                strncpy(a->Hash, f[2], 16);
                a->Hash[16] = 0;
                SaveAccounts();
                Note("New screen name: %s", a->Name);
            }
        } else if (!a) err = "There's no such screen name on this server. Tick \"Make this a new screen name\" to make it.";
        else if (strcmp(a->Hash, f[2])) err = "That password isn't right.";
        if (!err && Online(a->Name)) err = "That screen name is signed on somewhere else.";
        if (err) {
            Note("Sign on refused for %s: %s", f[1], err);
            ExReleaseFastMutex(&Lock);
            ChatLine(o, sizeof(o), "ERR", err, NULL);
            SendTo(c, o);
            return;
        }
        strcpy(c->Name, a->Name);
        strcpy(c->Status, "on");
        c->Away[0] = 0;
        c->SignedOn = TRUE;
        CHAR ip[16];
        NetFormatAddress(c->Addr, ip);
        Note("%s signed on (from %s)", c->Name, ip);
        ChatLine(o, sizeof(o), "WELCOME", c->Name, ServerName, NULL);
        SendTo(c, o);
        for (int i = 0; i < MAX_CLIENTS; i++)           /* who's here already */
            if (Clients[i].Used && Clients[i].SignedOn && &Clients[i] != c) { BuddyLine(&Clients[i], o, sizeof(o)); SendTo(c, o); }
        BuddyLine(c, o, sizeof(o));
        Tell(c, o);
        BOOLEAN any = FALSE;
        for (ULONG i = 0; i < WaitingCount; ) {        /* what came while they were away */
            if (!_stricmp(Held[i].To, c->Name)) {
                ChatLine(o, sizeof(o), "OFFLINE", Held[i].From, Held[i].When, Held[i].Text, NULL);
                SendTo(c, o);
                ExFreePool(Held[i].Text);
                Held[i] = Held[--WaitingCount];
                any = TRUE;
            } else i++;
        }
        if (any) SaveWaiting();
        ExReleaseFastMutex(&Lock);
        return;
    }
    if (!strcmp(f[0], "MSG") && k >= 3) {
        CLIENT *to = Online(f[1]);
        if (to) { ChatLine(o, sizeof(o), "MSG", c->Name, f[2], NULL); SendTo(to, o); }
        else if (FindAccount(f[1])) {
            if (WaitingCount < MAX_HELD) {
                HELD *w = &Held[WaitingCount];
                strncpy(w->To, FindAccount(f[1])->Name, 31);
                strcpy(w->From, c->Name);
                Stamp(w->When, sizeof(w->When));
                if ((w->Text = OfcStrDup(f[2]))) { WaitingCount++; SaveWaiting(); }
                ChatLine(o, sizeof(o), "ERR", "They aren't signed on; they'll get your message when they are.", NULL);
            } else ChatLine(o, sizeof(o), "ERR", "They aren't signed on, and the server can't keep any more messages.", NULL);
            SendTo(c, o);
        } else { ChatLine(o, sizeof(o), "ERR", "There's no one by that screen name on this server.", NULL); SendTo(c, o); }
    } else if (!strcmp(f[0], "TYPING") && k >= 2) {
        CLIENT *to = Online(f[1]);
        if (to) { ChatLine(o, sizeof(o), "TYPING", c->Name, NULL); SendTo(to, o); }
    } else if (!strcmp(f[0], "STATUS") && k >= 2) {
        strncpy(c->Status, !strcmp(f[1], "away") ? "away" : !strcmp(f[1], "idle") ? "idle" : "on", sizeof(c->Status) - 1);
        strncpy(c->Away, k >= 3 ? f[2] : "", sizeof(c->Away) - 1);
        c->Away[sizeof(c->Away) - 1] = 0;
        BuddyLine(c, o, sizeof(o));
        Tell(c, o);
        Changed = TRUE;
    } else if (!strcmp(f[0], "PING")) SendTo(c, "PONG\n");
    ExReleaseFastMutex(&Lock);
}

static VOID ClientThread(PVOID Ctx)
{
    CLIENT *c = Ctx;
    CHAR buf[CHAT_MAX_LINE * 2];
    ULONG have = 0;
    ULONGLONG heard = KeQueryTickCount();
    while (Going) {
        ULONG got;
        NTSTATUS st = NetTcpRecv(c->S, buf + have, sizeof(buf) - 1 - have, &got, 1000);
        if (st == STATUS_IO_TIMEOUT) { if (KeQueryTickCount() - heard > 95000) break; continue; }   /* no PING in 95 s: gone */
        if (!NT_SUCCESS(st) || !got) break;
        heard = KeQueryTickCount();
        have += got;
        buf[have] = 0;
        PCHAR nl;
        BOOLEAN bye = FALSE;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            if (nl > buf && nl[-1] == '\r') nl[-1] = 0;
            if (!strcmp(buf, "BYE")) bye = TRUE;
            else Line(c, buf);
            ULONG rest = have - (ULONG)(nl + 1 - buf);
            memmove(buf, nl + 1, rest);
            have = rest;
            buf[have] = 0;
        }
        if (have >= sizeof(buf) - 1) have = 0;
        if (bye) break;
    }
    ExAcquireFastMutex(&Lock);
    if (c->SignedOn) {
        Note("%s signed off", c->Name);
        CHAR o[64];
        ChatLine(o, sizeof(o), "GONE", c->Name, NULL);
        c->SignedOn = FALSE;
        Tell(c, o);
    }
    ExAcquireFastMutex(&c->SendLock);
    NetTcpClose(c->S);
    c->S = NULL;
    ExReleaseFastMutex(&c->SendLock);
    c->Used = FALSE;
    Changed = TRUE;
    ExReleaseFastMutex(&Lock);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID AcceptThread(PVOID Ctx)
{
    PNET_LISTENER l = Ctx;
    while (Going) {
        PNET_SOCKET s;
        ULONG from;
        if (!NT_SUCCESS(NetTcpAccept(l, 500, &s, &from))) continue;
        ExAcquireFastMutex(&Lock);
        CLIENT *c = NULL;
        for (int i = 0; i < MAX_CLIENTS; i++) if (!Clients[i].Used) { c = &Clients[i]; break; }
        if (!c) {
            Note("A connection was turned away: the server is full.");
            ExReleaseFastMutex(&Lock);
            NetTcpSend(s, "ERR\tThe server is full right now. Try again later.\n", 51, 2000);
            NetTcpClose(s);
            continue;
        }
        memset(c->Name, 0, sizeof(c->Name));
        c->Used = TRUE;
        c->SignedOn = FALSE;
        c->S = s;
        c->Addr = from;
        ExReleaseFastMutex(&Lock);
        PsCreateSystemThread(NULL, ClientThread, c, 9, "ChatClient");
    }
    /* stopping: everyone is told by their own thread, which sees Going cleared */
    NetTcpStopListening(l);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* "who's here?" on the local network: say there's a server */
static VOID Udp(ULONG Src, USHORT SrcPort, PUCHAR Data, ULONG Len)
{
    UNREFERENCED_PARAMETER(SrcPort);
    if (!Going || Len < 9 || memcmp(Data, "APXIM\tWHO", 9)) return;
    CHAR l[128], port[8];
    _snprintf(port, sizeof(port), "%u", CHAT_TCP_PORT);
    ChatLine(l, sizeof(l), "APXIM", "SERVER", ServerName, port, NULL);
    NetUdpSend(Src, CHAT_UDP_PORT, CHAT_UDP_PORT, l, (ULONG)strlen(l));
}

static CHAR StartError[160];

static VOID Start(VOID)
{
    if (Started) return;
    StartError[0] = 0;
    NTSTATUS st = STATUS_UNSUCCESSFUL;
    for (int tries = 0; tries < 8 && !NT_SUCCESS(st = NetTcpListen(CHAT_TCP_PORT, &Listener)); tries++) {
        LARGE_INTEGER t;
        t.QuadPart = KE_MS_TO_RELATIVE(150);
        KeDelayExecutionThread(KernelMode, FALSE, &t);
    }
    if (!NT_SUCCESS(st)) {
        strcpy(StartError, "The server couldn't start: something else here is using port 5190 (Apex Chat signed on to the local network?).");
        return;
    }
    Going = TRUE;
    Started = TRUE;
    NetUdpBind(CHAT_UDP_PORT, Udp);
    PsCreateSystemThread(NULL, AcceptThread, Listener, 9, "ChatServer");
    ExAcquireFastMutex(&Lock);
    Note("The server started.");
    ExReleaseFastMutex(&Lock);
}

static VOID Stop(VOID)
{
    if (!Started) return;
    Going = FALSE;
    Started = FALSE;
    Listener = NULL;
    NetUdpBind(CHAT_UDP_PORT, NULL);
    ExAcquireFastMutex(&Lock);
    for (int i = 0; i < MAX_CLIENTS; i++) if (Clients[i].Used && Clients[i].S) NetTcpAbort(Clients[i].S);
    Note("The server stopped.");
    ExReleaseFastMutex(&Lock);
}

/* ================================================================ the window */
static SHWINDOW Win;
enum { ID_START = 10, ID_ALLOW, ID_AUTO, ID_TAB, ID_REMOVE, ID_NAME, ID_ROW = 100 };
static int Tab;                                  /* 0 on now, 1 screen names, 2 what's happened */
static int Sel = -1;
static LONG Scroll;
static BOOLEAN AutoStart, EditingName;
static SH_EDIT EName;
static PCSTR const Tabs[3] = { "Signed On", "Screen Names", "Activity" };

static RECT TopButton(RECT c) { return MakeRect(c.right - 130, c.top + 22, 110, 32); }
static RECT AllowBox(RECT c) { return MakeRect(c.left + 20, c.top + 96, 260, 22); }
static RECT AutoBox(RECT c) { return MakeRect(c.left + 290, c.top + 96, 260, 22); }
static RECT NameField(RECT c) { return MakeRect(c.left + 120, c.top + 122, 220, 24); }
static RECT TabBar(RECT c) { return MakeRect(c.left + 16, c.top + 156, c.right - c.left - 32, 30); }
static RECT ListBox(RECT c) { return (RECT){ c.left + 16, c.top + 186, c.right - 16, c.bottom - 54 }; }
static RECT RemoveButton(RECT c) { return MakeRect(c.left + 16, c.bottom - 44, 190, 30); }
#define ROWH 22

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(246, 247, 249));
    CHAR sub[160];
    ExAcquireFastMutex(&Lock);
    ULONG on = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) if (Clients[i].Used && Clients[i].SignedOn) on++;
    NET_CONFIG cfg;
    NetQueryConfig(&cfg);
    CHAR ip[16];
    NetFormatAddress(cfg.Address, ip);
    if (Started) _snprintf(sub, sizeof(sub), "Running at %s - %u signed on, %u screen names", ip, on, AccountCount);
    else _snprintf(sub, sizeof(sub), "Stopped - %u screen names", AccountCount);
    LvHeader(s, MakeRect(c.left, c.top, c.right - c.left, 76), Icon, "Apex Chat Server", sub);
    ShDrawButton(s, TopButton(c), Started ? "Stop" : "Start", w->Hot == ID_START, w->Pressed == ID_START);
    /* a light: green running, grey stopped */
    ULONG lamp = Started ? RGB(70, 210, 90) : RGB(150, 156, 166);
    GdiRoundRect(s, MakeRect(TopButton(c).left - 22, c.top + 33, 12, 12), 6, lamp, lamp);
    RECT a = AllowBox(c);
    ShDrawCheckbox(s, a.left, a.top + 3, AllowNew, w->Hot == ID_ALLOW);
    FontDraw(s, Apxw.FontUi, a.left + 22, a.top + 16, "Let people make new screen names", RGB(30, 40, 54));
    a = AutoBox(c);
    ShDrawCheckbox(s, a.left, a.top + 3, AutoStart, w->Hot == ID_AUTO);
    FontDraw(s, Apxw.FontUi, a.left + 22, a.top + 16, "Start when Apex Chat Server opens", RGB(30, 40, 54));
    FontDraw(s, Apxw.FontUi, c.left + 20, c.top + 140, "Server name:", RGB(30, 40, 54));
    ShEditPaint(s, NameField(c), &EName, EditingName, (KeQueryTickCount() / 530) % 2 == 0);
    if (StartError[0]) ShDrawWrapped(s, Apxw.FontSmall, c.left + 350, c.top + 132, c.right - c.left - 370, StartError, RGB(180, 50, 40), 2);
    LvTabs(s, TabBar(c), Tabs, 3, Tab, w->Hot == ID_TAB ? -1 : -1);
    RECT lb = ListBox(c);
    GdiFillRect(s, lb, RGB(255, 255, 255));
    GdiRoundFrame(s, lb, 2, RGB(196, 200, 210));
    GdiSetClip(s, &lb);
    ULONG count = 0;
    LONG y = lb.top + 4 - Scroll;
    if (Tab == 0) {
        for (int i = 0; i < MAX_CLIENTS; i++) {
            CLIENT *cl = &Clients[i];
            if (!cl->Used || !cl->SignedOn) continue;
            RECT r = MakeRect(lb.left + 2, y, lb.right - lb.left - 4, ROWH);
            if (Sel == (int)count) GdiFillRect(s, r, RGB(204, 228, 252));
            ULONG col = !strcmp(cl->Status, "away") ? RGB(250, 170, 30) : RGB(60, 190, 80);
            GdiRoundRect(s, MakeRect(r.left + 8, r.top + 6, 10, 10), 5, col, col);
            FontDraw(s, Apxw.FontUiBold, r.left + 26, r.top + 16, cl->Name, RGB(20, 30, 44));
            CHAR t[260], a2[16];
            NetFormatAddress(cl->Addr, a2);
            if (!strcmp(cl->Status, "away")) _snprintf(t, sizeof(t), "%s - away: %s", a2, cl->Away);
            else _snprintf(t, sizeof(t), "%s", a2);
            FontDrawFit(s, Apxw.FontSmall, r.left + 200, r.top + 15, t, RGB(100, 110, 124), r.right - r.left - 210);
            y += ROWH;
            count++;
        }
        if (!count) FontDraw(s, Apxw.FontUi, lb.left + 12, lb.top + 22, Started ? "No one is signed on yet." : "The server is stopped. Click Start.", RGB(120, 128, 140));
    } else if (Tab == 1) {
        for (ULONG i = 0; i < AccountCount; i++) {
            RECT r = MakeRect(lb.left + 2, y, lb.right - lb.left - 4, ROWH);
            if (Sel == (int)i) GdiFillRect(s, r, RGB(204, 228, 252));
            else if (w->Hot == ID_ROW + (int)i) GdiFillRect(s, r, RGB(236, 244, 252));
            FontDraw(s, Apxw.FontUi, r.left + 10, r.top + 16, Accounts[i].Name, RGB(20, 30, 44));
            ULONG waiting = 0;
            for (ULONG k = 0; k < WaitingCount; k++) if (!_stricmp(Held[k].To, Accounts[i].Name)) waiting++;
            CHAR t[64];
            if (Online(Accounts[i].Name)) strcpy(t, "signed on");
            else if (waiting) _snprintf(t, sizeof(t), "%u message%s waiting", waiting, waiting == 1 ? "" : "s");
            else t[0] = 0;
            FontDraw(s, Apxw.FontSmall, r.left + 200, r.top + 15, t, RGB(100, 110, 124));
            y += ROWH;
        }
        count = AccountCount;
        if (!count) FontDraw(s, Apxw.FontUi, lb.left + 12, lb.top + 22, "No screen names yet. People make them from Apex Chat's Sign On.", RGB(120, 128, 140));
    } else {
        for (ULONG i = LogCount; i-- > 0; ) {                  /* newest first */
            FontDrawFit(s, Apxw.FontSmall, lb.left + 10, y + 15, Log[i], RGB(40, 50, 64), lb.right - lb.left - 30);
            y += ROWH - 4;
        }
        count = LogCount;
    }
    GdiSetClip(s, NULL);
    ExReleaseFastMutex(&Lock);
    LvScrollPaint(s, MakeRect(lb.right - 15, lb.top + 1, 14, lb.bottom - lb.top - 2), Scroll, lb.bottom - lb.top, (LONG)count * ROWH + 8, FALSE);
    if (Tab == 1) ShDrawButton(s, RemoveButton(c), "Remove Screen Name", w->Hot == ID_REMOVE, w->Pressed == ID_REMOVE);
    else FontDraw(s, Apxw.FontSmall, c.left + 18, c.bottom - 24,
                  "Apex Chat signs on here with \"A server\" and this computer's name or address.", RGB(110, 118, 130));
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = TopButton(c);
    if (PtInRect(&r, x, y)) return ID_START;
    r = AllowBox(c); if (PtInRect(&r, x, y)) return ID_ALLOW;
    r = AutoBox(c); if (PtInRect(&r, x, y)) return ID_AUTO;
    r = NameField(c); if (PtInRect(&r, x, y)) return ID_NAME;
    r = TabBar(c); if (PtInRect(&r, x, y)) return ID_TAB;
    r = RemoveButton(c); if (Tab == 1 && PtInRect(&r, x, y)) return ID_REMOVE;
    r = ListBox(c);
    if (PtInRect(&r, x, y)) { LONG i = (y - r.top - 4 + Scroll) / ROWH; return i >= 0 && i < 200 ? ID_ROW + (int)i : 0; }
    return 0;
}

static VOID SaveName(VOID)
{
    strncpy(ServerName, EName.Text[0] ? EName.Text : "Apex Chat Server", sizeof(ServerName) - 1);
    LvSet(&Set, "Name", ServerName);
    LvSettingsSave(&Set);
    EditingName = FALSE;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (EditingName && id != ID_NAME) SaveName();
    switch (id) {
    case ID_START: if (Started) Stop(); else Start(); break;
    case ID_ALLOW: AllowNew = !AllowNew; LvSetInt(&Set, "AllowNew", AllowNew); LvSettingsSave(&Set); break;
    case ID_AUTO: AutoStart = !AutoStart; LvSetInt(&Set, "AutoStart", AutoStart); LvSettingsSave(&Set); break;
    case ID_NAME: EditingName = TRUE; ShEditClick(&EName, NameField(c), x); break;
    case ID_TAB: { int t = LvTabAt(TabBar(c), Tabs, 3, x, y); if (t >= 0) { Tab = t; Sel = -1; Scroll = 0; } break; }
    case ID_REMOVE:
        ExAcquireFastMutex(&Lock);
        if (Sel >= 0 && (ULONG)Sel < AccountCount) {
            CLIENT *cl = Online(Accounts[Sel].Name);
            if (cl) NetTcpAbort(cl->S);
            Note("Screen name removed: %s", Accounts[Sel].Name);
            for (ULONG k = 0; k < WaitingCount; ) {
                if (!_stricmp(Held[k].To, Accounts[Sel].Name)) { ExFreePool(Held[k].Text); Held[k] = Held[--WaitingCount]; } else k++;
            }
            Accounts[Sel] = Accounts[--AccountCount];
            SaveAccounts();
            SaveWaiting();
            Sel = -1;
        }
        ExReleaseFastMutex(&Lock);
        break;
    default:
        if (id >= ID_ROW) Sel = id - ID_ROW;
        break;
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up || !EditingName) return;
    if (k->Ch == '\n' || k->Code == 0x01) { SaveName(); ShInvalidateWindow(w); return; }
    if (ShEditKey(&EName, k)) ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    Scroll = MAX(0, Scroll - Delta * 3 * ROWH / 120);
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    if (Changed) { Changed = FALSE; ShInvalidateWindow(w); }
}

static VOID CloseAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    Stop();
    ShCloseWindow(&Win);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    ExAcquireFastMutex(&Lock);
    ULONG on = 0;
    for (int i = 0; i < MAX_CLIENTS; i++) if (Clients[i].Used && Clients[i].SignedOn) on++;
    ExReleaseFastMutex(&Lock);
    if (on && Started) {
        static PCSTR const b[2] = { "Close", "Keep Running" };
        ShMessageBox(w, "Apex Chat Server", "People are signed on to this server. Closing it signs them all off.",
                     MB_ICON_WARNING, b, 2, 1, 1, CloseAnswer, NULL);
        return FALSE;
    }
    Stop();
    return TRUE;
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        ExInitializeFastMutex(&Lock);
        for (int i = 0; i < MAX_CLIENTS; i++) ExInitializeFastMutex(&Clients[i].SendLock);
        Icon = LvIcon(Args, L"CHATSRV.AIM");
        IconSmall = LvIcon(Args, L"CHATSRV16.AIM");
        LvDataFolder(L"Chat Server", Folder, 260);
        LvSettingsLoad(&Set, L"Chat Server\\server.ini");
        CHAR def[64];
        _snprintf(def, sizeof(def), "%s's Chat Server", ShComputerName[0] ? ShComputerName : "Apex");
        strncpy(ServerName, LvGet(&Set, "Name", def), sizeof(ServerName) - 1);
        ShEditSet(&EName, ServerName, FALSE);
        AllowNew = LvGetInt(&Set, "AllowNew", 1) != 0;
        AutoStart = LvGetInt(&Set, "AutoStart", 1) != 0;
        LoadAccounts();
        LoadWaiting();

        Win.Title = "Apex Chat Server";
        Win.Icon = IconSmall ? IconSmall : ShIcons.Pc16;
        RECT wa = ShWorkArea();
        Win.Rect = MakeRect(wa.left + 80, wa.top + 40, 640, MIN(520, wa.bottom - wa.top - 60));
        Win.MinW = 560;
        Win.MinH = 400;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Key = Key;
        Win.Wheel = Wheel;
        Win.Tick = Tick;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
        if (AutoStart) Start();
    }
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    UNREFERENCED_PARAMETER(SrvAtoi);
    return STATUS_SUCCESS;
}
