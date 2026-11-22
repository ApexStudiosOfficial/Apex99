/*
 * chat.c - Apex Chat (CHAT.EXE, Apex Live), Milestone 32: instant messages, in the spirit of the
 * late-90s messengers. A Sign On window, the Buddy List (groups you make, who's on and who's
 * away, your away message), and a window for each conversation.
 *
 * Two ways to be connected (live/common/chatproto.h):
 *   the local network   no server: everyone running Apex Chat finds everyone else by broadcast,
 *                       and messages go straight from one computer to the other;
 *   a server            Apex Chat Server (also on the Apex Live disc), on the network or further
 *                       away: names with passwords, messages kept for people who are away.
 * When a server answers on the local network, Sign On offers it.
 *
 * The network runs on threads of its own; they hand what arrives to the windows through a queue,
 * which the Buddy List's Tick empties.
 */
#include "lv.h"
#include "chatproto.h"

/* ================================================================ state */
enum { MODE_LAN, MODE_SERVER };
enum { ST_ON, ST_AWAY, ST_IDLE, ST_OFF };
static int ChatAtoi(PCSTR s) { int v = 0; while (*s >= '0' && *s <= '9') v = v * 10 + (*s++ - '0'); return v; }
static PCSTR const StatusWord[] = { "on", "away", "idle", "off" };

static LV_SETTINGS Set;
static CHAR MyName[32], AwayText[200], ServerAddr[64], ServerName[64], Password[64];
static int Mode = MODE_LAN, MyStatus = ST_ON;
static BOOLEAN SignedOn, Connecting;
static CHAR SignOnError[200];
static ULONG FoundServer;                     /* a server that answered WHO on the local network */
static USHORT FoundServerPort;
static CHAR FoundServerName[64];

/* everyone we know of: buddies, and (on the local network) whoever else is on */
#define MAX_PEOPLE 64
typedef struct { CHAR Name[32]; int Status; CHAR Away[200]; ULONG Addr; ULONGLONG Seen; int Group; BOOLEAN Buddy; ULONGLONG TypingUntil; } PERSON;
static PERSON People[MAX_PEOPLE];
static ULONG PeopleCount;
#define MAX_GROUPS 8
static CHAR Groups[MAX_GROUPS][32];
static ULONG GroupCount;
static BOOLEAN Collapsed[MAX_GROUPS + 2];

/* ================================================================ the queue from the network */
enum { EV_HELLO = 1, EV_BYE, EV_WHO, EV_SERVER, EV_MSG, EV_TYPING, EV_WELCOME, EV_ERR, EV_BUDDY, EV_GONE, EV_OFFLINE, EV_LOST };
typedef struct { int Kind; ULONG Addr; USHORT Port; CHAR A[64]; CHAR B[200]; CHAR Text[CHAT_MAX_LINE]; } EVENT;
#define QSIZE 64
static EVENT Queue[QSIZE];
static volatile LONG QHead, QTail;
static FAST_MUTEX QLock;

static VOID Push(int Kind, ULONG Addr, USHORT Port, PCSTR A, PCSTR B, PCSTR Text)
{
    ExAcquireFastMutex(&QLock);
    LONG next = (QTail + 1) % QSIZE;
    if (next != QHead) {
        EVENT *e = &Queue[QTail];
        e->Kind = Kind; e->Addr = Addr; e->Port = Port;
        strncpy(e->A, A ? A : "", sizeof(e->A) - 1); e->A[sizeof(e->A) - 1] = 0;
        strncpy(e->B, B ? B : "", sizeof(e->B) - 1); e->B[sizeof(e->B) - 1] = 0;
        strncpy(e->Text, Text ? Text : "", sizeof(e->Text) - 1); e->Text[sizeof(e->Text) - 1] = 0;
        QTail = next;
    }
    ExReleaseFastMutex(&QLock);
}

static BOOLEAN Pop(EVENT *Out)
{
    ExAcquireFastMutex(&QLock);
    BOOLEAN got = QHead != QTail;
    if (got) { *Out = Queue[QHead]; QHead = (QHead + 1) % QSIZE; }
    ExReleaseFastMutex(&QLock);
    return got;
}

/* what to send: lines for the server, or messages for peers (to Addr) */
typedef struct { ULONG Addr; CHAR Line[CHAT_MAX_LINE + 64]; } OUTGOING;
#define OSIZE 32
static OUTGOING Out[OSIZE];
static volatile LONG OHead, OTail;
static FAST_MUTEX OLock;
static KEVENT OutReady;

static VOID Send(ULONG Addr, PCSTR Line)
{
    ExAcquireFastMutex(&OLock);
    LONG next = (OTail + 1) % OSIZE;
    if (next != OHead) {
        Out[OTail].Addr = Addr;
        strncpy(Out[OTail].Line, Line, sizeof(Out[0].Line) - 1);
        Out[OTail].Line[sizeof(Out[0].Line) - 1] = 0;
        OTail = next;
    }
    ExReleaseFastMutex(&OLock);
    KeSetEvent(&OutReady, 0, FALSE);
}
static BOOLEAN TakeOut(OUTGOING *o)
{
    ExAcquireFastMutex(&OLock);
    BOOLEAN got = OHead != OTail;
    if (got) { *o = Out[OHead]; OHead = (OHead + 1) % OSIZE; }
    ExReleaseFastMutex(&OLock);
    return got;
}

/* ================================================================ the network: local */
static volatile BOOLEAN NetGoing;              /* the threads keep going while this is set */
static PNET_LISTENER Listener;

static VOID Udp(ULONG Src, USHORT SrcPort, PUCHAR Data, ULONG Len)
{
    CHAR l[600];
    ULONG n = MIN(Len, (ULONG)sizeof(l) - 1);
    memcpy(l, Data, n);
    l[n] = 0;
    while (n && (l[n - 1] == '\n' || l[n - 1] == '\r')) l[--n] = 0;
    char *f[6];
    int k = ChatFields(l, f, 6);
    if (k < 2 || strcmp(f[0], "APXIM")) return;
    if (!strcmp(f[1], "HELLO") && k >= 4) Push(EV_HELLO, Src, SrcPort, f[2], f[3], k >= 5 ? f[4] : "");
    else if (!strcmp(f[1], "BYE") && k >= 3) Push(EV_BYE, Src, SrcPort, f[2], NULL, NULL);
    else if (!strcmp(f[1], "WHO")) Push(EV_WHO, Src, SrcPort, NULL, NULL, NULL);
    else if (!strcmp(f[1], "SERVER") && k >= 4) Push(EV_SERVER, Src, (USHORT)ChatAtoi(f[3]), f[2], NULL, NULL);
}

static VOID UdpSend(ULONG To, PCSTR Line) { NetUdpSend(To, CHAT_UDP_PORT, CHAT_UDP_PORT, (PVOID)Line, (ULONG)strlen(Line)); }

static VOID Hello(ULONG To)
{
    CHAR l[400];
    ChatLine(l, sizeof(l), "APXIM", "HELLO", MyName, StatusWord[MyStatus], MyStatus == ST_AWAY ? AwayText : "", NULL);
    UdpSend(To, l);
}

/* messages from the others: one connection each */
static VOID ListenThread(PVOID Ctx)
{
    PNET_LISTENER l = (PNET_LISTENER)Ctx;           /* this thread's own: it stops listening when it ends */
    while (NetGoing) {
        PNET_SOCKET s;
        ULONG from;
        if (!NT_SUCCESS(NetTcpAccept(l, 500, &s, &from))) continue;
        CHAR buf[CHAT_MAX_LINE + 64];
        ULONG have = 0, got;
        while (have < sizeof(buf) - 1 && NT_SUCCESS(NetTcpRecv(s, buf + have, sizeof(buf) - 1 - have, &got, 3000)) && got) {
            have += got;
            buf[have] = 0;
            PCHAR nl;
            while ((nl = strchr(buf, '\n'))) {
                *nl = 0;
                char *f[4];
                int k = ChatFields(buf, f, 4);
                if (k >= 3 && !strcmp(f[0], "MSG")) Push(EV_MSG, from, 0, f[1], NULL, f[2]);
                else if (k >= 2 && !strcmp(f[0], "TYPING")) Push(EV_TYPING, from, 0, f[1], NULL, NULL);
                ULONG rest = have - (ULONG)(nl + 1 - buf);
                memmove(buf, nl + 1, rest);
                have = rest;
                buf[have] = 0;
            }
        }
        NetTcpClose(s);
    }
    NetTcpStopListening(l);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* the ones we send: one at a time, each its own connection */
static VOID SendThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    while (NetGoing && Mode == MODE_LAN) {
        LARGE_INTEGER t;
        t.QuadPart = KE_MS_TO_RELATIVE(500);
        KeWaitForSingleObject(&OutReady, Executive, KernelMode, FALSE, &t);
        KeClearEvent(&OutReady);
        OUTGOING o;
        while (NetGoing && TakeOut(&o)) {
            PNET_SOCKET s;
            if (!NT_SUCCESS(NetTcpConnect(o.Addr, CHAT_TCP_PORT, 4000, &s))) { Push(EV_ERR, o.Addr, 0, NULL, NULL, "The message couldn't be delivered."); continue; }
            NetTcpSend(s, o.Line, (ULONG)strlen(o.Line), 4000);
            NetTcpClose(s);
        }
    }
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ================================================================ the network: a server */
static VOID ServerThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    ULONG addr = 0;
    USHORT port = CHAT_TCP_PORT;
    CHAR host[64];
    strncpy(host, ServerAddr, sizeof(host) - 1);
    PCHAR colon = strchr(host, ':');
    if (colon) { *colon = 0; port = (USHORT)ChatAtoi(colon + 1); }
    if (!NetParseAddress(host, &addr) && !NT_SUCCESS(NetResolve(host, &addr, 5000))) {
        Push(EV_ERR, 0, 0, NULL, NULL, "The server's name couldn't be found.");
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    PNET_SOCKET s;
    if (!NT_SUCCESS(NetTcpConnect(addr, port, 6000, &s))) {
        Push(EV_ERR, 0, 0, NULL, NULL, "The server didn't answer. Check its address, and that Apex Chat Server is running.");
        PsTerminateSystemThread(STATUS_SUCCESS);
    }
    CHAR hash[17], l[CHAT_MAX_LINE + 64];
    ChatHash(MyName, Password, hash);
    ChatLine(l, sizeof(l), (PCSTR)Ctx ? "REGISTER" : "LOGIN", MyName, hash, NULL);
    NetTcpSend(s, l, (ULONG)strlen(l), 4000);
    CHAR buf[CHAT_MAX_LINE * 2];
    ULONG have = 0;
    ULONGLONG lastPing = KeQueryTickCount();
    while (NetGoing) {
        OUTGOING o;
        while (TakeOut(&o)) NetTcpSend(s, o.Line, (ULONG)strlen(o.Line), 4000);
        if (KeQueryTickCount() - lastPing > 30000) { lastPing = KeQueryTickCount(); NetTcpSend(s, "PING\n", 5, 4000); }
        ULONG got = 0;
        NTSTATUS st = NetTcpRecv(s, buf + have, sizeof(buf) - 1 - have, &got, 200);
        if (st == STATUS_IO_TIMEOUT) continue;
        if (!NT_SUCCESS(st) || !got) { if (NetGoing) Push(EV_LOST, 0, 0, NULL, NULL, NULL); break; }
        have += got;
        buf[have] = 0;
        PCHAR nl;
        while ((nl = strchr(buf, '\n'))) {
            *nl = 0;
            char *f[5];
            int k = ChatFields(buf, f, 5);
            if (k >= 1) {
                if (!strcmp(f[0], "WELCOME") && k >= 3) Push(EV_WELCOME, 0, 0, f[1], f[2], NULL);
                else if (!strcmp(f[0], "ERR") && k >= 2) Push(EV_ERR, 0, 0, NULL, NULL, f[1]);
                else if (!strcmp(f[0], "BUDDY") && k >= 3) Push(EV_BUDDY, 0, 0, f[1], f[2], k >= 4 ? f[3] : "");
                else if (!strcmp(f[0], "GONE") && k >= 2) Push(EV_GONE, 0, 0, f[1], NULL, NULL);
                else if (!strcmp(f[0], "MSG") && k >= 3) Push(EV_MSG, 0, 0, f[1], NULL, f[2]);
                else if (!strcmp(f[0], "OFFLINE") && k >= 4) Push(EV_OFFLINE, 0, 0, f[1], f[2], f[3]);
                else if (!strcmp(f[0], "TYPING") && k >= 2) Push(EV_TYPING, 0, 0, f[1], NULL, NULL);
            }
            ULONG rest = have - (ULONG)(nl + 1 - buf);
            memmove(buf, nl + 1, rest);
            have = rest;
            buf[have] = 0;
        }
        if (have >= sizeof(buf) - 1) have = 0;                    /* a line far too long: dropped */
    }
    NetTcpSend(s, "BYE\n", 4, 1000);
    NetTcpClose(s);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

/* ================================================================ people */
static PERSON *Find(PCSTR Name)
{
    for (ULONG i = 0; i < PeopleCount; i++) if (!_stricmp(People[i].Name, Name)) return &People[i];
    return NULL;
}
static PERSON *FindOrAdd(PCSTR Name)
{
    PERSON *p = Find(Name);
    if (p || PeopleCount >= MAX_PEOPLE || !Name[0]) return p;
    p = &People[PeopleCount++];
    memset(p, 0, sizeof(*p));
    strncpy(p->Name, Name, sizeof(p->Name) - 1);
    p->Status = ST_OFF;
    p->Group = -1;
    return p;
}
static int StatusOf(PCSTR w) { for (int i = 0; i < 4; i++) if (!_stricmp(w, StatusWord[i])) return i; return ST_ON; }

static VOID SaveBuddies(VOID)
{
    LvSetInt(&Set, "Groups", (LONG)GroupCount);
    for (ULONG g = 0; g < GroupCount; g++) {
        CHAR key[24], v[224];
        ULONG n = (ULONG)_snprintf(v, sizeof(v), "%s|", Groups[g]);
        for (ULONG i = 0; i < PeopleCount; i++)
            if (People[i].Buddy && People[i].Group == (int)g && n + strlen(People[i].Name) + 2 < sizeof(v))
                n += (ULONG)_snprintf(v + n, sizeof(v) - n, "%s,", People[i].Name);
        _snprintf(key, sizeof(key), "Group%u", g);
        LvSet(&Set, key, v);
    }
    LvSettingsSave(&Set);
}

static VOID LoadBuddies(VOID)
{
    GroupCount = 0;
    PeopleCount = 0;
    LONG n = LvGetInt(&Set, "Groups", 0);
    if (n <= 0) {                                     /* first time: the usual three groups */
        strcpy(Groups[0], "Buddies"); strcpy(Groups[1], "Family"); strcpy(Groups[2], "Co-Workers");
        GroupCount = 3;
        return;
    }
    for (LONG g = 0; g < n && g < MAX_GROUPS; g++) {
        CHAR key[24], v[224];
        _snprintf(key, sizeof(key), "Group%ld", g);
        strncpy(v, LvGet(&Set, key, "Buddies|"), sizeof(v) - 1);
        v[sizeof(v) - 1] = 0;
        PCHAR bar = strchr(v, '|');
        if (bar) *bar = 0;
        strncpy(Groups[GroupCount], v, 31);
        for (PCHAR p = bar ? bar + 1 : v + strlen(v); *p; ) {
            PCHAR e = strchr(p, ',');
            if (e) *e = 0;
            PERSON *b = FindOrAdd(p);
            if (b) { b->Buddy = TRUE; b->Group = (int)GroupCount; }
            if (!e) break;
            p = e + 1;
        }
        GroupCount++;
    }
}

/* ================================================================ conversations */
#define MAX_IMS 8
#define MAX_LINES 200
typedef struct { BOOLEAN Mine, System; CHAR Who[32]; CHAR When[12]; PCHAR Text; } IMLINE;
typedef struct {
    SHWINDOW W;
    CHAR Buddy[32], Title[96];
    IMLINE Lines[MAX_LINES];
    ULONG LineCount;
    OFC_TEXT Compose;
    LONG Scroll;                  /* from the bottom */
    BOOLEAN AutoReplied;
    ULONGLONG LastTyping;
} IM;
static IM Ims[MAX_IMS];
static PAPXIMAGE Icon, IconSmall;

static VOID Now(PCHAR Out, ULONG Size)
{
    TIME_FIELDS t;
    if (!HalQueryRealTimeClock(&t)) { Out[0] = 0; return; }
    _snprintf(Out, Size, "%u:%02u %s", t.Hour % 12 ? t.Hour % 12 : 12, t.Minute, t.Hour < 12 ? "AM" : "PM");
}

static VOID AddLine(IM *m, BOOLEAN Mine, BOOLEAN System, PCSTR Who, PCSTR Text)
{
    if (m->LineCount == MAX_LINES) {
        ExFreePool(m->Lines[0].Text);
        memmove(m->Lines, m->Lines + 1, sizeof(IMLINE) * (MAX_LINES - 1));
        m->LineCount--;
    }
    IMLINE *l = &m->Lines[m->LineCount];
    l->Mine = Mine;
    l->System = System;
    strncpy(l->Who, Who, sizeof(l->Who) - 1);
    l->Who[sizeof(l->Who) - 1] = 0;
    Now(l->When, sizeof(l->When));
    l->Text = OfcStrDup(Text);
    if (!l->Text) return;
    m->LineCount++;
    m->Scroll = 0;
    ShInvalidateWindow(&m->W);
}

static VOID ImPaint(PSHWINDOW w, PSURFACE s, RECT c);
static int  ImHit(PSHWINDOW w, LONG x, LONG y, RECT c);
static VOID ImClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl);
static VOID ImKey(PSHWINDOW w, PKEY_EVENT k);
static VOID ImWheel(PSHWINDOW w, LONG Delta);

static IM *ImOf(PSHWINDOW w) { for (int i = 0; i < MAX_IMS; i++) if (&Ims[i].W == w) return &Ims[i]; return NULL; }

static IM *OpenIm(PCSTR Buddy, BOOLEAN Front)
{
    IM *free = NULL;
    for (int i = 0; i < MAX_IMS; i++) {
        if (Ims[i].Buddy[0] && !_stricmp(Ims[i].Buddy, Buddy)) {
            if (!Ims[i].W.Open || Front) { ShOpenWindow(&Ims[i].W); if (Front) ShBringToFront(&Ims[i].W); }
            return &Ims[i];
        }
        if (!free && (!Ims[i].Buddy[0] || !Ims[i].W.Open)) free = &Ims[i];
    }
    if (!free) return NULL;
    IM *m = free;
    for (ULONG i = 0; i < m->LineCount; i++) ExFreePool(m->Lines[i].Text);
    BOOLEAN registered = m->W.Paint != NULL;
    memset(m->Buddy, 0, sizeof(m->Buddy));
    strncpy(m->Buddy, Buddy, sizeof(m->Buddy) - 1);
    m->LineCount = 0;
    m->Scroll = 0;
    m->AutoReplied = FALSE;
    _snprintf(m->Title, sizeof(m->Title), "%s - Instant Message", Buddy);
    m->W.Title = m->Title;
    if (!registered) {
        OfcTextInit(&m->Compose, Apxw.FontUi);
        m->W.Icon = IconSmall ? IconSmall : ShIcons.Doc16;
        m->W.MinW = 360;
        m->W.MinH = 300;
        m->W.Paint = ImPaint;
        m->W.HitTest = ImHit;
        m->W.Click = ImClick;
        m->W.Key = ImKey;
        m->W.Wheel = ImWheel;
        ShRegisterWindow(&m->W);
    }
    OfcTextSet(&m->Compose, "", 0);
    RECT wa = ShWorkArea();
    int k = (int)(m - Ims);
    m->W.Rect = MakeRect(wa.left + 120 + k * 26, wa.top + 60 + k * 26, 460, 420);
    ShOpenWindow(&m->W);
    if (Front) ShBringToFront(&m->W);
    return m;
}

/* ================================================================ sending */
static VOID SendMessage(IM *m, PCSTR Text)
{
    if (!SignedOn || !Text[0]) return;
    CHAR l[CHAT_MAX_LINE + 64];
    if (Mode == MODE_SERVER) ChatLine(l, sizeof(l), "MSG", m->Buddy, Text, NULL);
    else ChatLine(l, sizeof(l), "MSG", MyName, Text, NULL);
    PERSON *p = Find(m->Buddy);
    if (Mode == MODE_LAN) {
        if (!p || p->Status == ST_OFF || !p->Addr) { AddLine(m, FALSE, TRUE, "", "This buddy isn't signed on, so the message wasn't sent."); return; }
        Send(p->Addr, l);
    } else Send(0, l);
    AddLine(m, TRUE, FALSE, MyName, Text);
}

static VOID SendTyping(IM *m)
{
    ULONGLONG now = KeQueryTickCount();
    if (!SignedOn || now - m->LastTyping < 4000) return;
    m->LastTyping = now;
    CHAR l[128];
    PERSON *p = Find(m->Buddy);
    if (Mode == MODE_SERVER) { ChatLine(l, sizeof(l), "TYPING", m->Buddy, NULL); Send(0, l); }
    else if (p && p->Addr && p->Status != ST_OFF) { ChatLine(l, sizeof(l), "TYPING", MyName, NULL); Send(p->Addr, l); }
}

static VOID SetStatus(int St)
{
    MyStatus = St;
    if (!SignedOn) return;
    if (Mode == MODE_LAN) Hello(NetBroadcastAddress());
    else { CHAR l[300]; ChatLine(l, sizeof(l), "STATUS", StatusWord[St], St == ST_AWAY ? AwayText : "", NULL); Send(0, l); }
    for (int i = 0; i < MAX_IMS; i++) Ims[i].AutoReplied = FALSE;
}

/* ================================================================ the windows: Sign On and the Buddy List */
static SHWINDOW SignWin, ListWin;
enum { SO_NAME = 10, SO_PW, SO_MODE_LAN, SO_MODE_SRV, SO_SERVER, SO_SIGNON, SO_NEWNAME, SO_SAVEPW };
static SH_EDIT EName, EPw, EServer;
static int SoFocus = SO_NAME;
static BOOLEAN SavePw, NewAccount;

static RECT SoField(RECT c, int k) { return MakeRect(c.left + 30, c.top + 176 + k * 54, c.right - c.left - 60, 26); }
static RECT SoRadio(RECT c, int k) { return MakeRect(c.left + 30, c.top + 336 + k * 24, c.right - c.left - 60, 22); }
static RECT SoServerField(RECT c) { return MakeRect(c.left + 50, c.top + 386, c.right - c.left - 80, 24); }
static RECT SoButton(RECT c) { return MakeRect(c.right - 130, c.bottom - 50, 100, 30); }
static RECT SoSavePw(RECT c) { return MakeRect(c.left + 30, c.top + 284, 200, 22); }
static RECT SoNew(RECT c) { return MakeRect(c.left + 30, c.bottom - 44, 160, 20); }

static VOID SoPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(250, 250, 252));
    /* the banner: Apex Chat's colours, two bubbles */
    RECT band = MakeRect(c.left, c.top, c.right - c.left, 130);
    GdiGradientRect(s, band, RGB(255, 206, 70), RGB(240, 150, 30));
    GdiSoftGlow(s, c.right - 60, c.top + 20, 90, ARGB(90, 255, 255, 230));
    if (Icon) GdiDrawImageScaled(s, Icon, MakeRect(c.left + (c.right - c.left) / 2 - 32, c.top + 14, 64, 64), 255);
    LONG tw = FontMeasure(Apxw.FontDisplay, "Apex Chat");
    FontDraw(s, Apxw.FontDisplay, c.left + (c.right - c.left - tw) / 2, c.top + 114, "Apex Chat", RGB(90, 50, 0));
    PCSTR lab[2] = { "Screen Name", NewAccount ? "Password (for the new name)" : "Password" };
    for (int k = 0; k < 2; k++) {
        RECT f = SoField(c, k);
        FontDraw(s, Apxw.FontUiBold, f.left, f.top - 6, lab[k], RGB(40, 50, 64));
        BOOLEAN on = (ULONGLONG)(KeQueryTickCount() / 530) % 2 == 0;
        ShEditPaint(s, f, k ? &EPw : &EName, SoFocus == SO_NAME + k, on);
    }
    RECT sp = SoSavePw(c);
    ShDrawCheckbox(s, sp.left, sp.top + 4, SavePw, w->Hot == SO_SAVEPW);
    FontDraw(s, Apxw.FontUi, sp.left + 22, sp.top + 16, "Save password", RGB(40, 50, 64));
    FontDraw(s, Apxw.FontUiBold, c.left + 30, c.top + 326, "Connect to", RGB(40, 50, 64));
    PCSTR rl[2] = { "Everyone on this network", NULL };
    CHAR srv[96];
    if (FoundServer) { CHAR a[16]; NetFormatAddress(FoundServer, a); _snprintf(srv, sizeof(srv), "A server (found: %s)", FoundServerName[0] ? FoundServerName : a); }
    else strcpy(srv, "A server:");
    rl[1] = srv;
    for (int k = 0; k < 2; k++) {
        RECT r = SoRadio(c, k);
        RECT o = MakeRect(r.left + 2, r.top + 4, 14, 14);
        GdiRoundRect(s, o, 7, RGB(255, 255, 255), RGB(232, 236, 242));
        GdiRoundFrame(s, o, 7, w->Hot == SO_MODE_LAN + k ? ShColors.SelBorder : RGB(120, 128, 140));
        if (Mode == k) GdiRoundRect(s, MakeRect(o.left + 4, o.top + 4, 6, 6), 3, ShColors.Accent, ShColors.Accent);
        FontDraw(s, Apxw.FontUi, r.left + 24, r.top + 16, rl[k], RGB(40, 50, 64));
    }
    if (Mode == MODE_SERVER) ShEditPaint(s, SoServerField(c), &EServer, SoFocus == SO_SERVER, (KeQueryTickCount() / 530) % 2 == 0);
    if (SignOnError[0]) ShDrawWrapped(s, Apxw.FontSmall, c.left + 30, c.top + 432, c.right - c.left - 60, SignOnError, RGB(180, 50, 40), 3);
    if (Connecting) FontDraw(s, Apxw.FontUi, c.left + 30, c.bottom - 28, "Signing on...", RGB(90, 100, 114));
    else if (Mode == MODE_SERVER) {
        RECT n = SoNew(c);
        ShDrawCheckbox(s, n.left, n.top + 2, NewAccount, w->Hot == SO_NEWNAME);
        FontDraw(s, Apxw.FontSmall, n.left + 22, n.top + 14, "Make this a new screen name", RGB(40, 50, 64));
    }
    ShDrawButton(s, SoButton(c), "Sign On", w->Hot == SO_SIGNON, w->Pressed == SO_SIGNON);
}

static int SoHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    for (int k = 0; k < 2; k++) { r = SoField(c, k); if (PtInRect(&r, x, y)) return SO_NAME + k; }
    for (int k = 0; k < 2; k++) { r = SoRadio(c, k); if (PtInRect(&r, x, y)) return SO_MODE_LAN + k; }
    r = SoServerField(c); if (Mode == MODE_SERVER && PtInRect(&r, x, y)) return SO_SERVER;
    r = SoButton(c); if (PtInRect(&r, x, y)) return SO_SIGNON;
    r = SoSavePw(c); if (PtInRect(&r, x, y)) return SO_SAVEPW;
    r = SoNew(c); if (Mode == MODE_SERVER && PtInRect(&r, x, y)) return SO_NEWNAME;
    return 0;
}

static VOID SignOnNow(VOID);
static VOID SoClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(Dbl); UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    switch (id) {
    case SO_NAME: case SO_PW: SoFocus = id; ShEditClick(id == SO_NAME ? &EName : &EPw, SoField(c, id - SO_NAME), x); break;
    case SO_SERVER: SoFocus = id; ShEditClick(&EServer, SoServerField(c), x); break;
    case SO_MODE_LAN: Mode = MODE_LAN; break;
    case SO_MODE_SRV:
        Mode = MODE_SERVER;
        if (FoundServer && !EServer.Text[0]) { CHAR a[24]; NetFormatAddress(FoundServer, a); ShEditSet(&EServer, a, FALSE); }
        SoFocus = SO_SERVER;
        break;
    case SO_SAVEPW: SavePw = !SavePw; break;
    case SO_NEWNAME: NewAccount = !NewAccount; break;
    case SO_SIGNON: SignOnNow(); break;
    }
    ShInvalidateWindow(w);
}

static VOID SoKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Ch == '\n') { SignOnNow(); return; }
    if (k->Code == 0x0F) { SoFocus = SoFocus == SO_NAME ? SO_PW : SoFocus == SO_PW && Mode == MODE_SERVER ? SO_SERVER : SO_NAME; ShInvalidateWindow(w); return; }
    PSH_EDIT e = SoFocus == SO_NAME ? &EName : SoFocus == SO_PW ? &EPw : &EServer;
    if (ShEditKey(e, k)) { SignOnError[0] = 0; ShInvalidateWindow(w); }
}

/* ---------------------------------------------------------------- the Buddy List */
enum { BL_STATUS = 10, BL_GROUP = 20, BL_PERSON = 40, BL_IM = 200, BL_ADD, BL_AWAY, BL_SIGNOFF, BL_ADDOK, BL_ADDCANCEL, BL_ADDEDIT,
       BL_ADDGROUP, BL_AWAYEDIT, BL_AWAYOK, BL_SCROLL };
static int Selected = -1;
static BOOLEAN Adding, SettingAway;
static SH_EDIT EAdd, EAway;
static int AddGroup;
static LONG ListScroll;

typedef struct { int Kind; int Index; } ROW;               /* Kind 0: group header (Index: group, MAX_GROUPS = others, +1 offline); 1: person */
static ROW Rows[MAX_PEOPLE + MAX_GROUPS + 4];
static ULONG RowCount;

static VOID BuildRows(VOID)
{
    RowCount = 0;
    for (int g = 0; g <= (int)GroupCount + 1; g++) {
        int gi = g < (int)GroupCount ? g : g == (int)GroupCount ? MAX_GROUPS : MAX_GROUPS + 1;
        if (gi == MAX_GROUPS && Mode == MODE_SERVER) { /* others online: everyone on the server too */ }
        Rows[RowCount++] = (ROW){ 0, gi };
        if (Collapsed[gi == MAX_GROUPS ? MAX_GROUPS : gi == MAX_GROUPS + 1 ? MAX_GROUPS + 1 : gi]) continue;
        for (ULONG i = 0; i < PeopleCount; i++) {
            PERSON *p = &People[i];
            BOOLEAN on = p->Status != ST_OFF;
            BOOLEAN here = gi < MAX_GROUPS ? (p->Buddy && p->Group == gi && on) : gi == MAX_GROUPS ? (!p->Buddy && on) : (p->Buddy && !on);
            if (here) Rows[RowCount++] = (ROW){ 1, (int)i };
        }
    }
}

static RECT ListArea(RECT c) { return (RECT){ c.left + 6, c.top + 86, c.right - 6, c.bottom - (Adding || SettingAway ? 128 : 52) }; }
#define BL_ROW 22
static RECT RowRect(RECT c, ULONG i) { RECT a = ListArea(c); return MakeRect(a.left + 1, a.top + 1 + (LONG)i * BL_ROW - ListScroll, a.right - a.left - 16, BL_ROW); }
static RECT BlButton(RECT c, int k) { LONG w = (c.right - c.left - 20) / 4; return MakeRect(c.left + 6 + k * (w + 3), c.bottom - 42, w, 34); }
static RECT StatusRect(RECT c) { return MakeRect(c.left + 66, c.top + 48, c.right - c.left - 76, 24); }
static RECT AddEditRect(RECT c) { return MakeRect(c.left + 10, c.bottom - 118, c.right - c.left - 20, 24); }
static RECT AddGroupRect(RECT c) { return MakeRect(c.left + 10, c.bottom - 88, c.right - c.left - 20, 24); }
static RECT AddOk(RECT c) { return MakeRect(c.right - 168, c.bottom - 40, 76, 28); }
static RECT AddCancel(RECT c) { return MakeRect(c.right - 86, c.bottom - 40, 76, 28); }

static VOID Dot(PSURFACE s, LONG x, LONG y, int St)
{
    ULONG col = St == ST_ON ? RGB(60, 190, 80) : St == ST_AWAY ? RGB(250, 170, 30) : St == ST_IDLE ? RGB(160, 166, 176) : RGB(200, 204, 210);
    GdiRoundRect(s, MakeRect(x, y, 10, 10), 5, col, col);
    if (St == ST_AWAY) GdiFillRect(s, MakeRect(x + 4, y + 2, 2, 4), RGB(255, 255, 255));
}

static VOID BlPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(248, 248, 250));
    RECT band = MakeRect(c.left, c.top, c.right - c.left, 80);
    GdiGradientRect(s, band, RGB(255, 214, 90), RGB(244, 164, 40));
    if (Icon) GdiDrawImageScaled(s, Icon, MakeRect(c.left + 10, c.top + 12, 46, 46), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 66, c.top + 26, MyName, RGB(70, 40, 0));
    CHAR st[96];
    _snprintf(st, sizeof(st), "%s", MyStatus == ST_AWAY ? "Away" : "Available");
    ShDrawCombo(s, StatusRect(c), st, w->Hot == BL_STATUS, TRUE);
    RECT a = ListArea(c);
    GdiFillRect(s, a, RGB(255, 255, 255));
    GdiRoundFrame(s, a, 2, RGB(200, 204, 212));
    BuildRows();
    GdiSetClip(s, &a);
    for (ULONG i = 0; i < RowCount; i++) {
        RECT r = RowRect(c, i);
        if (r.bottom < a.top || r.top > a.bottom) continue;
        if (Rows[i].Kind == 0) {
            int g = Rows[i].Index;
            ULONG on = 0, all = 0;
            for (ULONG k = 0; k < PeopleCount; k++) {
                PERSON *p = &People[k];
                if (g < MAX_GROUPS) { if (p->Buddy && p->Group == g) { all++; if (p->Status != ST_OFF) on++; } }
                else if (g == MAX_GROUPS) { if (!p->Buddy && p->Status != ST_OFF) { all++; on++; } }
                else if (p->Buddy && p->Status == ST_OFF) all++;
            }
            CHAR t[64];
            PCSTR name = g < MAX_GROUPS ? Groups[g] : g == MAX_GROUPS ? (Mode == MODE_LAN ? "On this network" : "Others online") : "Offline";
            if (g <= MAX_GROUPS) _snprintf(t, sizeof(t), "%s (%u/%u)", name, on, all); else _snprintf(t, sizeof(t), "%s (%u)", name, all);
            BOOLEAN col = Collapsed[g];
            if (w->Hot == BL_GROUP + (int)i) GdiFillRect(s, r, RGB(240, 244, 250));
            /* the open/closed triangle */
            for (int k = 0; k < 5; k++) {
                if (col) GdiFillRect(s, MakeRect(r.left + 8 + k, r.top + 6 + k, 1, 10 - 2 * k), RGB(90, 96, 110));
                else GdiFillRect(s, MakeRect(r.left + 6 + k, r.top + 9 + k, 10 - 2 * k, 1), RGB(90, 96, 110));
            }
            FontDraw(s, Apxw.FontUiBold, r.left + 22, r.top + 16, t, RGB(40, 50, 64));
        } else {
            PERSON *p = &People[Rows[i].Index];
            BOOLEAN sel = Selected == Rows[i].Index;
            if (sel) GdiFillRect(s, r, RGB(204, 228, 252));
            else if (w->Hot == BL_PERSON + (int)i) GdiFillRect(s, r, RGB(236, 244, 252));
            Dot(s, r.left + 26, r.top + 6, p->Status);
            ULONG ink = p->Status == ST_OFF ? RGB(140, 146, 156) : p->Status == ST_AWAY ? RGB(120, 100, 60) : RGB(20, 30, 44);
            FontDraw(s, Apxw.FontUi, r.left + 44, r.top + 16, p->Name, ink);
            if (p->Status == ST_AWAY && p->Away[0]) {
                LONG x0 = r.left + 52 + FontMeasure(Apxw.FontUi, p->Name);
                FontDrawFit(s, Apxw.FontSmall, x0, r.top + 15, p->Away, RGB(150, 130, 90), r.right - x0 - 4);
            }
        }
    }
    GdiSetClip(s, NULL);
    RECT bar = MakeRect(a.right - 15, a.top + 1, 14, a.bottom - a.top - 2);
    LvScrollPaint(s, bar, ListScroll, a.bottom - a.top, (LONG)RowCount * BL_ROW + 4, w->Hot == BL_SCROLL);
    if (Adding) {
        FontDraw(s, Apxw.FontSmall, c.left + 10, c.bottom - 122, "Screen name to add:", RGB(60, 70, 84));
        ShEditPaint(s, AddEditRect(c), &EAdd, TRUE, (KeQueryTickCount() / 530) % 2 == 0);
        CHAR g[64];
        _snprintf(g, sizeof(g), "Group: %s", Groups[AddGroup]);
        ShDrawCombo(s, AddGroupRect(c), g, w->Hot == BL_ADDGROUP, TRUE);
        ShDrawButton(s, AddOk(c), "Add", w->Hot == BL_ADDOK, FALSE);
        ShDrawButton(s, AddCancel(c), "Cancel", w->Hot == BL_ADDCANCEL, FALSE);
    } else if (SettingAway) {
        FontDraw(s, Apxw.FontSmall, c.left + 10, c.bottom - 122, "Your away message:", RGB(60, 70, 84));
        ShEditPaint(s, AddEditRect(c), &EAway, TRUE, (KeQueryTickCount() / 530) % 2 == 0);
        ShDrawButton(s, AddOk(c), "I'm Away", w->Hot == BL_AWAYOK, FALSE);
        ShDrawButton(s, AddCancel(c), "Cancel", w->Hot == BL_ADDCANCEL, FALSE);
    } else {
        static PCSTR const names[4] = { "IM", "Add", "Away", "Sign Off" };
        for (int k = 0; k < 4; k++) {
            PCSTR n = k == 2 && MyStatus == ST_AWAY ? "I'm Back" : names[k];
            ShDrawButton(s, BlButton(c, k), n, w->Hot == BL_IM + k, w->Pressed == BL_IM + k);
        }
    }
}

static int BlHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = StatusRect(c);
    if (PtInRect(&r, x, y)) return BL_STATUS;
    RECT a = ListArea(c);
    RECT bar = MakeRect(a.right - 15, a.top + 1, 14, a.bottom - a.top - 2);
    if (PtInRect(&bar, x, y)) return BL_SCROLL;
    if (PtInRect(&a, x, y)) {
        for (ULONG i = 0; i < RowCount; i++) { r = RowRect(c, i); if (PtInRect(&r, x, y)) return (Rows[i].Kind ? BL_PERSON : BL_GROUP) + (int)i; }
        return 0;
    }
    if (Adding || SettingAway) {
        r = AddOk(c); if (PtInRect(&r, x, y)) return Adding ? BL_ADDOK : BL_AWAYOK;
        r = AddCancel(c); if (PtInRect(&r, x, y)) return BL_ADDCANCEL;
        r = AddEditRect(c); if (PtInRect(&r, x, y)) return Adding ? BL_ADDEDIT : BL_AWAYEDIT;
        r = AddGroupRect(c); if (Adding && PtInRect(&r, x, y)) return BL_ADDGROUP;
        return 0;
    }
    for (int k = 0; k < 4; k++) { r = BlButton(c, k); if (PtInRect(&r, x, y)) return BL_IM + k; }
    return 0;
}

static VOID SignOff(VOID);
static PCSTR StatusList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); static PCSTR const t[] = { "Available", "Away...", "Sign Off" }; return t[i]; }
static PCSTR GroupList(LONG i, PAPXFONT *F) { UNREFERENCED_PARAMETER(F); return Groups[i]; }

static VOID BlClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    if (id >= OFC_LISTITEM - 1 && id < OFC_LISTITEM + 64 && OfcListIsOpen()) {
        if (id == OFC_LISTITEM - 1) return;
        LONG k = id - OFC_LISTITEM;
        int f = OfcListFor();
        OfcListClose(w);
        if (f == BL_STATUS) {
            if (k == 0) SetStatus(ST_ON);
            else if (k == 1) { SettingAway = TRUE; ShEditSet(&EAway, AwayText[0] ? AwayText : "I'm away from my computer right now.", TRUE); }
            else SignOff();
        } else if (f == BL_ADDGROUP) AddGroup = (int)k;
        ShInvalidateWindow(w);
        return;
    }
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id >= BL_GROUP && id < BL_PERSON) { Collapsed[Rows[id - BL_GROUP].Index] ^= 1; ShInvalidateWindow(w); return; }
    if (id >= BL_PERSON && id < BL_IM) {
        Selected = Rows[id - BL_PERSON].Index;
        if (Dbl) OpenIm(People[Selected].Name, TRUE);
        ShInvalidateWindow(w);
        return;
    }
    switch (id) {
    case BL_STATUS: OfcListOpen(w, StatusRect(c), BL_STATUS, 3, StatusList, MyStatus == ST_AWAY ? 1 : 0, 24, StatusRect(c).right - StatusRect(c).left); break;
    case BL_IM:
        if (Selected >= 0 && (ULONG)Selected < PeopleCount) OpenIm(People[Selected].Name, TRUE);
        else OfcMessage(w, "Apex Chat", "Pick a buddy in the list first, then click IM (or double-click the buddy).");
        break;
    case BL_ADD: Adding = TRUE; AddGroup = 0; ShEditSet(&EAdd, Selected >= 0 && !People[Selected].Buddy ? People[Selected].Name : "", TRUE); break;
    case BL_AWAY:
        if (MyStatus == ST_AWAY) SetStatus(ST_ON);
        else { SettingAway = TRUE; ShEditSet(&EAway, AwayText[0] ? AwayText : "I'm away from my computer right now.", TRUE); }
        break;
    case BL_SIGNOFF: SignOff(); return;
    case BL_ADDGROUP: OfcListOpen(w, AddGroupRect(c), BL_ADDGROUP, (LONG)GroupCount, GroupList, AddGroup, 24, AddGroupRect(c).right - AddGroupRect(c).left); break;
    case BL_ADDEDIT: ShEditClick(&EAdd, AddEditRect(c), x); break;
    case BL_AWAYEDIT: ShEditClick(&EAway, AddEditRect(c), x); break;
    case BL_ADDCANCEL: Adding = SettingAway = FALSE; break;
    case BL_ADDOK:
        if (EAdd.Text[0]) {
            PERSON *p = FindOrAdd(EAdd.Text);
            if (p) { p->Buddy = TRUE; p->Group = AddGroup; SaveBuddies(); }
        }
        Adding = FALSE;
        break;
    case BL_AWAYOK:
        strncpy(AwayText, EAway.Text, sizeof(AwayText) - 1);
        LvSet(&Set, "Away", AwayText);
        LvSettingsSave(&Set);
        SettingAway = FALSE;
        SetStatus(ST_AWAY);
        break;
    }
    ShInvalidateWindow(w);
}

static VOID BlContext(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id < BL_PERSON || id >= BL_IM) return;
    Selected = Rows[id - BL_PERSON].Index;
    static PCSTR const items[] = { "Send Instant Message", "Add to Buddy List", "Remove from Buddy List" };
    OfcMenu(w, x, y, items, 3, 7000, -1);
    ShInvalidateWindow(w);
}
static VOID BlMenu(PSHWINDOW w, int Cmd)
{
    if (Selected < 0 || (ULONG)Selected >= PeopleCount) return;
    PERSON *p = &People[Selected];
    if (Cmd == 7000) OpenIm(p->Name, TRUE);
    else if (Cmd == 7001) { if (!p->Buddy) { p->Buddy = TRUE; p->Group = 0; SaveBuddies(); } }
    else if (Cmd == 7002) { p->Buddy = FALSE; p->Group = -1; SaveBuddies(); }
    ShInvalidateWindow(w);
}

static VOID BlKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (Adding || SettingAway) {
        if (k->Ch == '\n') { BlClick(w, Adding ? BL_ADDOK : BL_AWAYOK, 0, 0, FALSE); return; }
        if (k->Code == 0x01) { Adding = SettingAway = FALSE; ShInvalidateWindow(w); return; }
        if (ShEditKey(Adding ? &EAdd : &EAway, k)) ShInvalidateWindow(w);
        return;
    }
    if (k->Ch == '\n' && Selected >= 0) OpenIm(People[Selected].Name, TRUE);
}

static VOID BlWheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    RECT c = ShClientRect(w), a = ListArea(c);
    ListScroll = LvClamp(ListScroll - Delta * 3 * BL_ROW / 120, 0, MAX(0, (LONG)RowCount * BL_ROW + 4 - (a.bottom - a.top)));
    ShInvalidateWindow(w);
}

/* the queue, emptied every pass */
static VOID Handle(EVENT *e)
{
    PERSON *p;
    switch (e->Kind) {
    case EV_HELLO:
        if (!SignedOn || Mode != MODE_LAN || !_stricmp(e->A, MyName)) break;
        p = FindOrAdd(e->A);
        if (!p) break;
        if (p->Status == ST_OFF) {
            if (p->Buddy) ShPlaySound(SND_DING);
            if (!p->Addr) Hello(e->Addr);                     /* tell the newcomer about us at once */
        }
        p->Status = StatusOf(e->B);
        strncpy(p->Away, e->Text, sizeof(p->Away) - 1);
        p->Addr = e->Addr;
        p->Seen = KeQueryTickCount();
        break;
    case EV_BYE:
        if ((p = Find(e->A))) { p->Status = ST_OFF; p->Addr = 0; }
        break;
    case EV_WHO:
        if (SignedOn && Mode == MODE_LAN) Hello(e->Addr);
        break;
    case EV_SERVER:
        FoundServer = e->Addr;
        FoundServerPort = e->Port;
        strncpy(FoundServerName, e->A, sizeof(FoundServerName) - 1);
        ShInvalidateWindow(&SignWin);
        break;
    case EV_WELCOME:
        Connecting = FALSE;
        SignedOn = TRUE;
        strncpy(ServerName, e->B, sizeof(ServerName) - 1);
        ShCloseWindow(&SignWin);
        ShOpenWindow(&ListWin);
        ShBringToFront(&ListWin);
        ShPlaySound(SND_LOGON);
        break;
    case EV_ERR:
        if (Connecting || !SignedOn) {
            Connecting = FALSE;
            NetGoing = FALSE;
            strncpy(SignOnError, e->Text, sizeof(SignOnError) - 1);
            ShInvalidateWindow(&SignWin);
        } else {
            for (int i = 0; i < MAX_IMS; i++)
                if (Ims[i].W.Open && Ims[i].Buddy[0] && (Mode == MODE_SERVER || (Find(Ims[i].Buddy) && Find(Ims[i].Buddy)->Addr == e->Addr)))
                    AddLine(&Ims[i], FALSE, TRUE, "", e->Text);
        }
        break;
    case EV_BUDDY:
        if (_stricmp(e->A, MyName) && (p = FindOrAdd(e->A))) {
            if (p->Status == ST_OFF && p->Buddy) ShPlaySound(SND_DING);
            p->Status = StatusOf(e->B);
            strncpy(p->Away, e->Text, sizeof(p->Away) - 1);
        }
        break;
    case EV_GONE:
        if ((p = Find(e->A))) p->Status = ST_OFF;
        break;
    case EV_TYPING:
        if ((p = Find(e->A))) {
            p->TypingUntil = KeQueryTickCount() + 6000;
            for (int i = 0; i < MAX_IMS; i++) if (Ims[i].W.Open && !_stricmp(Ims[i].Buddy, e->A)) ShInvalidateWindow(&Ims[i].W);
        }
        break;
    case EV_MSG:
    case EV_OFFLINE: {
        if (Mode == MODE_LAN && e->Addr && (p = FindOrAdd(e->A)) && !p->Addr) { p->Addr = e->Addr; if (p->Status == ST_OFF) p->Status = ST_ON; }
        if ((p = Find(e->A))) p->TypingUntil = 0;
        IM *m = OpenIm(e->A, FALSE);
        if (!m) break;
        CHAR t[CHAT_MAX_LINE + 64];
        if (e->Kind == EV_OFFLINE) _snprintf(t, sizeof(t), "(sent %s while you were away) %s", e->B, e->Text);
        else strncpy(t, e->Text, sizeof(t) - 1);
        t[sizeof(t) - 1] = 0;
        AddLine(m, FALSE, FALSE, e->A, t);
        ShPlaySound(SND_NOTIFY);
        if (MyStatus == ST_AWAY && !m->AutoReplied && e->Kind == EV_MSG) {
            m->AutoReplied = TRUE;
            CHAR r[260];
            _snprintf(r, sizeof(r), "Auto response from %s: %s", MyName, AwayText);
            SendMessage(m, r);
        }
        break;
    }
    case EV_LOST:
        if (SignedOn) {
            SignOff();
            strcpy(SignOnError, "The connection to the server was lost.");
            ShInvalidateWindow(&SignWin);
        }
        break;
    }
    ShInvalidateWindow(&ListWin);
}

static VOID BlTick(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    EVENT e;
    int n = 0;
    while (n++ < 16 && Pop(&e)) Handle(&e);
    if (SignedOn && Mode == MODE_LAN) {
        static ULONGLONG lastHello;
        ULONGLONG now = KeQueryTickCount();
        if (now - lastHello > 20000) { lastHello = now; Hello(NetBroadcastAddress()); }
        for (ULONG i = 0; i < PeopleCount; i++)                  /* not heard from in a minute: gone */
            if (People[i].Status != ST_OFF && People[i].Seen && now - People[i].Seen > 65000) { People[i].Status = ST_OFF; People[i].Addr = 0; ShInvalidateWindow(&ListWin); }
    }
}

/* the Sign On window ticks too (for a server found while it's up, and the answer to signing on) */
static VOID SoTick(PSHWINDOW w) { if (!ListWin.Open) BlTick(w); }

/* ================================================================ signing on and off */
static VOID StartNetwork(VOID)
{
    NetGoing = TRUE;
    if (Mode == MODE_LAN) {
        NetUdpBind(CHAT_UDP_PORT, Udp);
        NTSTATUS st = STATUS_UNSUCCESSFUL;
        for (int tries = 0; tries < 8 && !NT_SUCCESS(st = NetTcpListen(CHAT_TCP_PORT, &Listener)); tries++) {
            LARGE_INTEGER t;                      /* the last session's listener may still be closing */
            t.QuadPart = KE_MS_TO_RELATIVE(150);
            KeDelayExecutionThread(KernelMode, FALSE, &t);
        }
        if (!NT_SUCCESS(st)) {
            strcpy(SignOnError, "Apex Chat couldn't listen for messages (is another Apex Chat or Apex Chat Server running here?).");
            NetGoing = FALSE;
            return;
        }
        PsCreateSystemThread(NULL, ListenThread, Listener, 9, "ChatListen");
        PsCreateSystemThread(NULL, SendThread, NULL, 9, "ChatSend");
    } else {
        PsCreateSystemThread(NULL, ServerThread, (PVOID)(ULONG_PTR)NewAccount, 9, "ChatServer");
    }
}

static VOID SignOnNow(VOID)
{
    if (Connecting) return;
    SignOnError[0] = 0;
    if (!EName.Text[0]) { strcpy(SignOnError, "Type a screen name first."); ShInvalidateWindow(&SignWin); return; }
    for (PCSTR p = EName.Text; *p; p++)
        if (*p == '\t' || *p == '\\') { strcpy(SignOnError, "A screen name can't have tabs or backslashes in it."); ShInvalidateWindow(&SignWin); return; }
    NET_CONFIG cfg;
    NetQueryConfig(&cfg);
    if (!cfg.Address) { strcpy(SignOnError, "This computer isn't connected to a network."); ShInvalidateWindow(&SignWin); return; }
    strncpy(MyName, EName.Text, sizeof(MyName) - 1);
    strncpy(Password, EPw.Text, sizeof(Password) - 1);
    strncpy(ServerAddr, EServer.Text, sizeof(ServerAddr) - 1);
    if (Mode == MODE_SERVER && !ServerAddr[0]) { strcpy(SignOnError, "Type the server's name or address."); ShInvalidateWindow(&SignWin); return; }
    LvSet(&Set, "Name", MyName);
    LvSet(&Set, "Server", ServerAddr);
    LvSetInt(&Set, "Mode", Mode);
    LvSetInt(&Set, "SavePassword", SavePw);
    LvSet(&Set, "Password", SavePw ? Password : "");
    LvSettingsSave(&Set);
    MyStatus = ST_ON;
    for (ULONG i = 0; i < PeopleCount; i++) { People[i].Status = ST_OFF; People[i].Addr = 0; }
    for (ULONG i = 0; i < PeopleCount; ) { if (!People[i].Buddy) People[i] = People[--PeopleCount]; else i++; }
    StartNetwork();
    if (!NetGoing) { ShInvalidateWindow(&SignWin); return; }
    if (Mode == MODE_LAN) {
        SignedOn = TRUE;
        Hello(NetBroadcastAddress());
        UdpSend(NetBroadcastAddress(), "APXIM\tWHO\n");
        ShCloseWindow(&SignWin);
        ShOpenWindow(&ListWin);
        ShBringToFront(&ListWin);
        ShPlaySound(SND_LOGON);
    } else Connecting = TRUE;
    ShInvalidateWindow(&SignWin);
}

static VOID SignOff(VOID)
{
    if (SignedOn && Mode == MODE_LAN) { CHAR l[96]; ChatLine(l, sizeof(l), "APXIM", "BYE", MyName, NULL); UdpSend(NetBroadcastAddress(), l); }
    SignedOn = FALSE;
    Connecting = FALSE;
    NetGoing = FALSE;
    KeSetEvent(&OutReady, 0, FALSE);
    Listener = NULL;                              /* ListenThread stops listening as it ends */
    for (ULONG i = 0; i < PeopleCount; i++) { People[i].Status = ST_OFF; People[i].Addr = 0; }
    ShPlaySound(SND_LOGOFF);
    ShCloseWindow(&ListWin);
    ShOpenWindow(&SignWin);
    ShBringToFront(&SignWin);
}

static BOOLEAN BlQueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); if (SignedOn) SignOff(); return TRUE; }

/* ================================================================ the IM windows */
enum { IM_LOG = 10, IM_COMPOSE, IM_SEND, IM_SCROLL };
static RECT ImLog(RECT c) { return (RECT){ c.left + 8, c.top + 40, c.right - 8, c.bottom - 120 }; }
static RECT ImCompose(RECT c) { return (RECT){ c.left + 8, c.bottom - 110, c.right - 8, c.bottom - 46 }; }
static RECT ImSend(RECT c) { return MakeRect(c.right - 96, c.bottom - 40, 88, 30); }

static LONG LineHeight(IMLINE *l, LONG Width)
{
    CHAR head[64];
    _snprintf(head, sizeof(head), "%s (%s): ", l->Who, l->When);
    LONG first = l->System ? 0 : FontMeasure(Apxw.FontUiBold, head);
    UNREFERENCED_PARAMETER(first);
    LONG h = ShDrawWrapped(NULL, Apxw.FontUi, 0, 0, Width - first, l->Text, 0, 40);
    return h + 4;
}

static VOID ImPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    IM *m = ImOf(w);
    if (!m) return;
    GdiFillRect(s, c, RGB(240, 240, 242));
    PERSON *p = Find(m->Buddy);
    Dot(s, c.left + 12, c.top + 13, p ? p->Status : ST_OFF);
    FontDraw(s, Apxw.FontUiBold, c.left + 30, c.top + 22, m->Buddy, RGB(20, 30, 44));
    CHAR t[260];
    if (p && p->TypingUntil > KeQueryTickCount()) _snprintf(t, sizeof(t), "%s is typing...", m->Buddy);
    else if (!p || p->Status == ST_OFF) strcpy(t, "Not signed on");
    else if (p->Status == ST_AWAY) _snprintf(t, sizeof(t), "Away: %s", p->Away);
    else strcpy(t, "Available");
    FontDrawFit(s, Apxw.FontSmall, c.left + 40 + FontMeasure(Apxw.FontUiBold, m->Buddy), c.top + 21, t, RGB(110, 118, 130), c.right - c.left - 160);
    RECT lg = ImLog(c);
    GdiFillRect(s, lg, RGB(255, 255, 255));
    GdiRoundFrame(s, lg, 2, RGB(196, 200, 210));
    GdiSetClip(s, &lg);
    LONG width = lg.right - lg.left - 16;
    /* from the bottom up */
    LONG y = lg.bottom - 6 + m->Scroll;
    for (ULONG i = m->LineCount; i-- > 0 && y > lg.top; ) {
        IMLINE *l = &m->Lines[i];
        LONG h = LineHeight(l, width);
        y -= h;
        LONG base = y + Apxw.FontUi->Ascent;
        if (l->System) { ShDrawWrapped(s, Apxw.FontSmall, lg.left + 8, base, width, l->Text, RGB(130, 100, 60), 40); continue; }
        CHAR head[64];
        _snprintf(head, sizeof(head), "%s (%s): ", l->Who, l->When);
        ULONG col = l->Mine ? RGB(200, 40, 40) : RGB(30, 80, 200);
        LONG hw = FontDraw(s, Apxw.FontUiBold, lg.left + 8, base, head, col);         /* its width */
        ShDrawWrapped(s, Apxw.FontUi, lg.left + 8 + hw, base, width - hw, l->Text, RGB(20, 24, 30), 40);
    }
    GdiSetClip(s, NULL);
    RECT cp = ImCompose(c);
    GdiFillRect(s, cp, RGB(255, 255, 255));
    GdiRoundFrame(s, cp, 2, w->Hot == IM_COMPOSE ? ShColors.SelBorder : RGB(170, 176, 186));
    OfcTextPaint(&m->Compose, s, InflateRectR(cp, -4), TRUE, (KeQueryTickCount() / 530) % 2 == 0);
    FontDraw(s, Apxw.FontSmall, c.left + 10, c.bottom - 20, SignedOn ? "Enter sends; Shift+Enter starts a new line." : "You're signed off.", RGB(120, 128, 140));
    ShDrawButton(s, ImSend(c), "Send", w->Hot == IM_SEND, w->Pressed == IM_SEND);
}

static int ImHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = ImSend(c);
    if (PtInRect(&r, x, y)) return IM_SEND;
    r = ImCompose(c);
    if (PtInRect(&r, x, y)) return IM_COMPOSE;
    r = ImLog(c);
    if (PtInRect(&r, x, y)) return IM_LOG;
    return 0;
}

static VOID SendCompose(IM *m)
{
    if (!m->Compose.Len) return;
    CHAR t[CHAT_MAX_LINE];
    ULONG n = MIN(m->Compose.Len, (ULONG)sizeof(t) - 1);
    memcpy(t, m->Compose.Text, n);
    t[n] = 0;
    SendMessage(m, t);
    OfcTextSet(&m->Compose, "", 0);
}

static VOID ImClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    IM *m = ImOf(w);
    if (!m) return;
    RECT c = ShClientRect(w);
    if (id == IM_SEND) SendCompose(m);
    else if (id == IM_COMPOSE) OfcTextClick(&m->Compose, InflateRectR(ImCompose(c), -4), x, y, FALSE, Dbl);
    ShInvalidateWindow(w);
}

static VOID ImKey(PSHWINDOW w, PKEY_EVENT k)
{
    IM *m = ImOf(w);
    if (!m || k->Up) return;
    if (k->Ch == '\n' && !k->Shift) { SendCompose(m); ShInvalidateWindow(w); return; }
    if (k->Code == 0x01) { ShCloseWindow(w); return; }
    if (OfcTextKey(&m->Compose, k)) { if (k->Ch) SendTyping(m); ShInvalidateWindow(w); }
}

static VOID ImWheel(PSHWINDOW w, LONG Delta)
{
    IM *m = ImOf(w);
    if (!m) return;
    m->Scroll = MAX(0, m->Scroll + Delta / 2);
    ShInvalidateWindow(w);
}

/* ================================================================ the program */
NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        ExInitializeFastMutex(&QLock);
        ExInitializeFastMutex(&OLock);
        KeInitializeEvent(&OutReady, SynchronizationEvent, FALSE);
        Icon = LvIcon(Args, L"CHAT.AIM");
        IconSmall = LvIcon(Args, L"CHAT16.AIM");
        LvSettingsLoad(&Set, L"chat.ini");
        LoadBuddies();
        ShEditSet(&EName, LvGet(&Set, "Name", ShUserName), FALSE);
        SavePw = LvGetInt(&Set, "SavePassword", 0) != 0;
        ShEditSet(&EPw, SavePw ? LvGet(&Set, "Password", "") : "", FALSE);
        EPw.Password = TRUE;
        ShEditSet(&EServer, LvGet(&Set, "Server", ""), FALSE);
        Mode = (int)LvGetInt(&Set, "Mode", MODE_LAN);
        strncpy(AwayText, LvGet(&Set, "Away", ""), sizeof(AwayText) - 1);

        SignWin.Title = "Apex Chat - Sign On";
        SignWin.Icon = IconSmall ? IconSmall : ShIcons.Doc16;
        RECT wa = ShWorkArea();
        SignWin.Rect = MakeRect(wa.left + (wa.right - wa.left - 300) / 2, wa.top + 30, 300, MIN(560, wa.bottom - wa.top - 40));
        SignWin.FixedSize = TRUE;
        SignWin.Paint = SoPaint;
        SignWin.HitTest = SoHit;
        SignWin.Click = SoClick;
        SignWin.Key = SoKey;
        SignWin.Tick = SoTick;
        ShRegisterWindow(&SignWin);

        ListWin.Title = "Buddy List";
        ListWin.Icon = SignWin.Icon;
        ListWin.Rect = MakeRect(wa.right - 280, wa.top + 20, 260, MIN(600, wa.bottom - wa.top - 40));
        ListWin.MinW = 240;
        ListWin.MinH = 360;
        ListWin.Paint = BlPaint;
        ListWin.HitTest = BlHit;
        ListWin.Click = BlClick;
        ListWin.Key = BlKey;
        ListWin.Wheel = BlWheel;
        ListWin.Tick = BlTick;
        ListWin.ContextMenu = BlContext;
        ListWin.MenuCommand = BlMenu;
        ListWin.QueryClose = BlQueryClose;
        ShRegisterWindow(&ListWin);
        /* listening from the start, for a server answering on this network */
        NetUdpBind(CHAT_UDP_PORT, Udp);
        UdpSend(NetBroadcastAddress(), "APXIM\tWHO\n");
    }
    if (SignedOn) { ShOpenWindow(&ListWin); ShBringToFront(&ListWin); }
    else { ShOpenWindow(&SignWin); ShBringToFront(&SignWin); }
    return STATUS_SUCCESS;
}
