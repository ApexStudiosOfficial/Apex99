/*
 * mailnet.c - Send/Receive: SMTP out, IMAP in, on a thread of its own so the window keeps
 * working. Ports 993 (IMAP) and 465 (SMTP) are TLS from the start (BearSSL, through
 * NetTlsConnect); any other port is a plain connection, for servers on your own network.
 *
 * The UI thread starts a run with NetStart and watches NetDone; the worker writes the
 * messages it downloads straight into the store, and NetStatus says how it went.
 */
#include "mail.h"

volatile LONG NetBusy, NetDone;
volatile BOOLEAN NetTesting;
CHAR NetStatus[200];
ULONG NetNew;
static BOOLEAN JobSend, JobReceive, JobTest;
static ACCOUNT JobAcct;                 /* a copy: the window may change Acct meanwhile */

#define TIMEOUT 20000

typedef struct _CONN {
    PNET_TLS Tls;
    PNET_SOCKET Sock;
    CHAR Buf[16384];
    ULONG Have, Pos;
} CONN;

static NTSTATUS ConnOpen(CONN *c, PCSTR Host, USHORT Port)
{
    memset(c, 0, sizeof(*c));
    ULONG addr;
    NTSTATUS st = NetResolve(Host, &addr, 8000);
    if (!NT_SUCCESS(st)) return st;
    if (Port == 993 || Port == 465 || Port == 995) return NetTlsConnect(Host, addr, Port, TIMEOUT, &c->Tls);
    return NetTcpConnect(addr, Port, TIMEOUT, &c->Sock);
}
static VOID ConnClose(CONN *c)
{
    if (c->Tls) NetTlsClose(c->Tls);
    if (c->Sock) NetTcpClose(c->Sock);
    c->Tls = NULL; c->Sock = NULL;
}
static NTSTATUS ConnSend(CONN *c, PCSTR Data, ULONG Len)
{
    return c->Tls ? NetTlsSend(c->Tls, Data, Len, TIMEOUT) : NetTcpSend(c->Sock, Data, Len, TIMEOUT);
}
static NTSTATUS ConnPrintf(CONN *c, PCSTR Fmt, ...)
{
    CHAR b[600];
    va_list ap;
    va_start(ap, Fmt);
    _vsnprintf(b, sizeof(b) - 1, Fmt, ap);
    va_end(ap);
    b[sizeof(b) - 1] = 0;
    return ConnSend(c, b, (ULONG)strlen(b));
}
static BOOLEAN Fill(CONN *c)
{
    if (c->Pos > 0) { memmove(c->Buf, c->Buf + c->Pos, c->Have - c->Pos); c->Have -= c->Pos; c->Pos = 0; }
    if (c->Have >= sizeof(c->Buf)) return FALSE;
    ULONG got = 0;
    NTSTATUS st = c->Tls ? NetTlsRecv(c->Tls, c->Buf + c->Have, sizeof(c->Buf) - c->Have, &got, TIMEOUT)
                         : NetTcpRecv(c->Sock, c->Buf + c->Have, sizeof(c->Buf) - c->Have, &got, TIMEOUT);
    if (!NT_SUCCESS(st) || !got) return FALSE;
    c->Have += got;
    return TRUE;
}
/* a line, without its CRLF; FALSE when the connection's gone */
static BOOLEAN ConnLine(CONN *c, PCHAR Out, ULONG Size)
{
    for (;;) {
        for (ULONG i = c->Pos; i < c->Have; i++) if (c->Buf[i] == '\n') {
            ULONG n = i - c->Pos;
            if (n && c->Buf[i - 1] == '\r') n--;
            _snprintf(Out, Size, "%.*s", (int)MIN(n, Size - 1), c->Buf + c->Pos);
            c->Pos = i + 1;
            return TRUE;
        }
        if (!Fill(c)) return FALSE;
    }
}
/* exactly Len bytes (an IMAP literal) */
static BOOLEAN ConnRead(CONN *c, PCHAR Out, ULONG Len)
{
    ULONG got = 0;
    while (got < Len) {
        if (c->Pos == c->Have && !Fill(c)) return FALSE;
        ULONG n = MIN(Len - got, c->Have - c->Pos);
        memcpy(Out + got, c->Buf + c->Pos, n);
        c->Pos += n;
        got += n;
    }
    return TRUE;
}

static VOID Say(PCSTR Fmt, ...)
{
    va_list ap;
    va_start(ap, Fmt);
    _vsnprintf(NetStatus, sizeof(NetStatus) - 1, Fmt, ap);
    va_end(ap);
    NetStatus[sizeof(NetStatus) - 1] = 0;
}
static PCSTR Why(NTSTATUS st, CONN *c)
{
    if (c && c->Tls && NetTlsLastError(c->Tls)) return NetTlsLastError(c->Tls);
    switch (st) {
    case STATUS_BAD_NETWORK_NAME: return "the server's name wasn't found";
    case STATUS_CONNECTION_REFUSED: return "the server refused the connection";
    case STATUS_IO_TIMEOUT: return "the server didn't answer";
    case STATUS_INVALID_CERTIFICATE: return "the server's certificate isn't trusted";
    case STATUS_HOST_UNREACHABLE: case STATUS_NETWORK_UNREACHABLE: return "the network can't reach the server";
    default: return "the connection failed";
    }
}

/* ------------------------------------------------------------ SMTP */
static int SmtpReply(CONN *c, PCHAR Last, ULONG Size)
{
    CHAR line[512];
    for (;;) {
        if (!ConnLine(c, line, sizeof(line))) return -1;
        if (strlen(line) < 3) continue;
        if (line[3] != '-') { if (Last) _snprintf(Last, Size, "%s", line); return (line[0] - '0') * 100 + (line[1] - '0') * 10 + (line[2] - '0'); }
    }
}
static BOOLEAN SmtpSend(CONN *c, PCSTR Data, ULONG Len, PCHAR Err, ULONG ErrSize)
{
    CHAR last[300], from[160], to[300], cc[300], list[24][160];
    MSGHDR h;
    memset(&h, 0, sizeof(h));
    ParseHeaders(Data, Len, &h);
    AddressOnly(JobAcct.Email[0] ? JobAcct.Email : h.From, from, sizeof(from));
    _snprintf(to, sizeof(to), "%s", h.To);
    _snprintf(cc, sizeof(cc), "%s", h.Cc);
    ULONG n = SplitAddresses(to, list, 24);
    n += SplitAddresses(cc, list + n, 24 - n);
    ConnPrintf(c, "MAIL FROM:<%s>\r\n", from);
    if (SmtpReply(c, last, sizeof(last)) / 100 != 2) { _snprintf(Err, ErrSize, "the server wouldn't take mail from %s (%s)", from, last); return FALSE; }
    ULONG ok = 0;
    for (ULONG i = 0; i < n; i++) {
        CHAR a[160];
        AddressOnly(list[i], a, sizeof(a));
        if (IsLocalAddress(a, NULL, 0)) { DeliverLocal(a, Data, Len); ok++; continue; }
        ConnPrintf(c, "RCPT TO:<%s>\r\n", a);
        if (SmtpReply(c, last, sizeof(last)) / 100 == 2) ok++;
        else { _snprintf(Err, ErrSize, "the server wouldn't send to %s (%s)", a, last); ConnPrintf(c, "RSET\r\n"); SmtpReply(c, NULL, 0); return FALSE; }
    }
    if (!ok) { _snprintf(Err, ErrSize, "the message has no one to send it to"); return FALSE; }
    ConnPrintf(c, "DATA\r\n");
    if (SmtpReply(c, last, sizeof(last)) != 354) { _snprintf(Err, ErrSize, "the server refused the message (%s)", last); return FALSE; }
    /* the message, with lines that start with a dot doubled */
    OFC_BUF b = { 0 };
    BOOLEAN bol = TRUE;
    for (ULONG i = 0; i < Len; i++) {
        if (bol && Data[i] == '.') OfcPuts(&b, ".");
        if (Data[i] == '\n' && (i == 0 || Data[i - 1] != '\r')) OfcPuts(&b, "\r");
        OfcPut(&b, Data + i, 1);
        bol = Data[i] == '\n';
    }
    if (!bol) OfcPuts(&b, "\r\n");
    OfcPuts(&b, ".\r\n");
    NTSTATUS st = b.Data ? ConnSend(c, b.Data, b.Len) : STATUS_NO_MEMORY;
    OfcBufFree(&b);
    if (!NT_SUCCESS(st) || SmtpReply(c, last, sizeof(last)) / 100 != 2) { _snprintf(Err, ErrSize, "the server didn't accept the message (%s)", last); return FALSE; }
    return TRUE;
}
typedef struct { WCHAR Names[64][48]; ULONG Count; } FILES;
static VOID EachFile(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Size); UNREFERENCED_PARAMETER(Written);
    FILES *f = Ctx;
    if (!Folder && OfcHasExt(Name, L".eml") && f->Count < 64 && wcslen(Name) < 48) wcscpy(f->Names[f->Count++], Name);
}
static BOOLEAN DoSend(ULONG *Sent)
{
    WCHAR out[260];
    FolderPath(F_OUTBOX, out, ARRAYSIZE(out));
    FILES *f = OfcAlloc(sizeof(FILES));
    if (!f) return FALSE;
    OfcListFolder(out, EachFile, f);
    *Sent = 0;
    if (!f->Count && !JobTest) { ExFreePool(f); return TRUE; }
    if (!JobAcct.SmtpHost[0]) { Say("Messages are waiting in the Outbox: set up the outgoing (SMTP) server in Account Settings."); ExFreePool(f); return FALSE; }
    Say("Connecting to %s...", JobAcct.SmtpHost);
    CONN *c = OfcAlloc(sizeof(CONN));
    if (!c) { ExFreePool(f); return FALSE; }
    NTSTATUS st = ConnOpen(c, JobAcct.SmtpHost, JobAcct.SmtpPort);
    CHAR last[300], err[300] = "";
    BOOLEAN ok = FALSE;
    if (!NT_SUCCESS(st)) { Say("Sending reported an error: %s (%s, port %u).", Why(st, c), JobAcct.SmtpHost, JobAcct.SmtpPort); goto done; }
    if (SmtpReply(c, last, sizeof(last)) != 220) { Say("Sending reported an error: the server said \"%s\".", last); goto done; }
    ConnPrintf(c, "EHLO %s\r\n", ShComputerName[0] ? ShComputerName : "apexos");
    if (SmtpReply(c, last, sizeof(last)) / 100 != 2) { ConnPrintf(c, "HELO apexos\r\n"); SmtpReply(c, last, sizeof(last)); }
    if (JobAcct.User[0]) {
        /* AUTH PLAIN: \0user\0password, in base64 */
        UCHAR raw[300];
        ULONG ul = (ULONG)strlen(JobAcct.User), pl = (ULONG)strlen(JobAcct.Password);
        if (ul + pl + 2 < sizeof(raw)) {
            raw[0] = 0; memcpy(raw + 1, JobAcct.User, ul); raw[1 + ul] = 0; memcpy(raw + 2 + ul, JobAcct.Password, pl);
            OFC_BUF e = { 0 };
            OfcBase64(&e, raw, ul + pl + 2);
            ConnPrintf(c, "AUTH PLAIN %.*s\r\n", (int)e.Len, e.Data ? e.Data : "");
            OfcBufFree(&e);
            if (SmtpReply(c, last, sizeof(last)) != 235) { Say("Sending reported an error: the user name or password wasn't accepted (%s).", last); goto done; }
        }
    }
    if (JobTest) { Say("The outgoing server (%s) accepted the account settings.", JobAcct.SmtpHost); ok = TRUE; ConnPrintf(c, "QUIT\r\n"); goto done; }
    for (ULONG i = 0; i < f->Count; i++) {
        WCHAR path[300];
        ShJoinPath(path, ARRAYSIZE(path), out, f->Names[i]);
        PVOID data;
        ULONG len;
        if (!NT_SUCCESS(IoReadWholeFile(path, &data, &len))) continue;
        Say("Sending message %lu of %lu...", i + 1, f->Count);
        if (SmtpSend(c, data, len, err, sizeof(err))) { MoveMessage(F_OUTBOX, f->Names[i], F_SENT); (*Sent)++; }
        ExFreePool(data);
        if (err[0]) break;
    }
    ConnPrintf(c, "QUIT\r\n");
    SmtpReply(c, NULL, 0);
    ok = !err[0];
    if (!ok) Say("Sending reported an error: %s.", err);
done:
    ConnClose(c);
    ExFreePool(c);
    ExFreePool(f);
    return ok;
}

/* ------------------------------------------------------------ IMAP */
static ULONG Tag;
static VOID Quoted(PCHAR Out, ULONG Size, PCSTR In)
{
    ULONG o = 0;
    Out[o++] = '"';
    for (; *In && o + 3 < Size; In++) { if (*In == '"' || *In == '\\') Out[o++] = '\\'; Out[o++] = *In; }
    Out[o++] = '"';
    Out[o] = 0;
}
/* sends a command and reads to its tagged reply; Each sees the untagged lines (and literals) */
typedef BOOLEAN (*IMAP_EACH)(CONN *c, PCHAR Line, PVOID Ctx);
static BOOLEAN ImapCmd(CONN *c, PCHAR Last, ULONG Size, IMAP_EACH Each, PVOID Ctx, PCSTR Fmt, ...)
{
    CHAR cmd[600], tag[16], line[2048];
    va_list ap;
    va_start(ap, Fmt);
    _vsnprintf(cmd, sizeof(cmd) - 4, Fmt, ap);
    va_end(ap);
    cmd[sizeof(cmd) - 4] = 0;
    _snprintf(tag, sizeof(tag), "a%03lu", ++Tag);
    if (!NT_SUCCESS(ConnPrintf(c, "%s %s\r\n", tag, cmd))) return FALSE;
    ULONG tl = (ULONG)strlen(tag);
    for (;;) {
        if (!ConnLine(c, line, sizeof(line))) { if (Last) _snprintf(Last, Size, "the connection was lost"); return FALSE; }
        if (!strncmp(line, tag, tl) && line[tl] == ' ') {
            if (Last) _snprintf(Last, Size, "%s", line + tl + 1);
            return !_strnicmp(line + tl + 1, "OK", 2);
        }
        if (Each && !Each(c, line, Ctx)) return FALSE;
        else if (!Each) {
            /* skip the literals of lines we don't want */
            ULONG n = (ULONG)strlen(line);
            if (n > 2 && line[n - 1] == '}') {
                PCHAR br = strrchr(line, '{');
                ULONG sz = 0;
                for (PCHAR p = br ? br + 1 : line + n; isdigit_(*p); p++) sz = sz * 10 + (ULONG)(*p - '0');
                while (sz) { CHAR skip[512]; ULONG k = MIN(sz, (ULONG)sizeof(skip)); if (!ConnRead(c, skip, k)) return FALSE; sz -= k; }
            }
        }
    }
}
typedef struct { ULONG Uids[2000]; ULONG Count; } UIDS;
static BOOLEAN OnSearch(CONN *c, PCHAR Line, PVOID Ctx)
{
    UNREFERENCED_PARAMETER(c);
    UIDS *u = Ctx;
    if (_strnicmp(Line, "* SEARCH", 8)) return TRUE;
    for (PCHAR p = Line + 8; *p;) {
        while (*p == ' ') p++;
        ULONG v = 0;
        BOOLEAN any = FALSE;
        while (isdigit_(*p)) { v = v * 10 + (ULONG)(*p++ - '0'); any = TRUE; }
        if (!any) break;
        if (u->Count < ARRAYSIZE(u->Uids)) u->Uids[u->Count++] = v;
    }
    return TRUE;
}
typedef struct { BOOLEAN Got; BOOLEAN Seen; PCHAR Data; ULONG Len; } FETCHED;
static BOOLEAN OnFetch(CONN *c, PCHAR Line, PVOID Ctx)
{
    FETCHED *f = Ctx;
    ULONG n = (ULONG)strlen(Line);
    if (strstr(Line, "\\Seen")) f->Seen = TRUE;
    if (n > 2 && Line[n - 1] == '}') {
        PCHAR br = strrchr(Line, '{');
        ULONG sz = 0;
        for (PCHAR p = br ? br + 1 : Line + n; isdigit_(*p); p++) sz = sz * 10 + (ULONG)(*p - '0');
        if (sz > 32 * 1024 * 1024) return FALSE;            /* not one this size */
        PCHAR d = ExAllocatePoolWithTag(NonPagedPool, sz + 1, 'imPA');
        if (!d) return FALSE;
        if (!ConnRead(c, d, sz)) { ExFreePool(d); return FALSE; }
        d[sz] = 0;
        if (f->Data) ExFreePool(f->Data);
        f->Data = d; f->Len = sz; f->Got = TRUE;
    }
    return TRUE;
}
/* which UIDs we already have: imap-uids.txt, with the server and user they're for */
static BOOLEAN HaveUid(PCSTR List, ULONG Uid)
{
    CHAR k[16];
    _snprintf(k, sizeof(k), "\n%lu\n", Uid);
    return List && strstr(List, k) != NULL;
}
static BOOLEAN DoReceive(VOID)
{
    if (!JobAcct.ImapHost[0]) { if (JobTest) Say("Set up the incoming (IMAP) server to receive mail."); return !JobTest; }
    Say("Connecting to %s...", JobAcct.ImapHost);
    CONN *c = OfcAlloc(sizeof(CONN));
    UIDS *u = OfcAlloc(sizeof(UIDS));
    BOOLEAN ok = FALSE;
    CHAR last[300], line[600], user[300], pass[300];
    PCHAR known = NULL;
    OFC_BUF add = { 0 };
    if (!c || !u) goto out;
    NTSTATUS st = ConnOpen(c, JobAcct.ImapHost, JobAcct.ImapPort);
    if (!NT_SUCCESS(st)) { Say("Receiving reported an error: %s (%s, port %u).", Why(st, c), JobAcct.ImapHost, JobAcct.ImapPort); goto out; }
    if (!ConnLine(c, line, sizeof(line)) || _strnicmp(line, "* OK", 4)) { Say("Receiving reported an error: %s isn't an IMAP server.", JobAcct.ImapHost); goto out; }
    Quoted(user, sizeof(user), JobAcct.User[0] ? JobAcct.User : JobAcct.Email);
    Quoted(pass, sizeof(pass), JobAcct.Password);
    if (!ImapCmd(c, last, sizeof(last), NULL, NULL, "LOGIN %s %s", user, pass)) { Say("Receiving reported an error: the user name or password wasn't accepted (%s).", last); goto out; }
    if (JobTest) { Say("The incoming server (%s) accepted the account settings.", JobAcct.ImapHost); ok = TRUE; ImapCmd(c, NULL, 0, NULL, NULL, "LOGOUT"); goto out; }
    if (!ImapCmd(c, last, sizeof(last), NULL, NULL, "SELECT INBOX")) { Say("Receiving reported an error: the Inbox couldn't be opened (%s).", last); goto out; }
    if (!ImapCmd(c, last, sizeof(last), OnSearch, u, "UID SEARCH ALL")) { Say("Receiving reported an error: %s.", last); goto out; }
    /* the list of what's been downloaded already */
    WCHAR kp[300];
    ShJoinPath(kp, ARRAYSIZE(kp), StoreRoot, L"imap-uids.txt");
    PVOID kd = NULL;
    ULONG kl = 0;
    CHAR who[300];
    _snprintf(who, sizeof(who), "%s %s", JobAcct.ImapHost, user);
    if (NT_SUCCESS(IoReadWholeFile(kp, &kd, &kl))) {
        known = ExAllocatePoolWithTag(NonPagedPool, kl + 3, 'imPA');
        if (known) { known[0] = '\n'; memcpy(known + 1, kd, kl); known[kl + 1] = 0; }
        ExFreePool(kd);
        /* for another server or user, start again */
        if (known && _strnicmp(known + 1, who, strlen(who))) { ExFreePool(known); known = NULL; }
    }
    if (!known) OfcPrintf(&add, "%s\n", who);
    /* the newest 100 we don't have */
    ULONG first = u->Count > 100 ? u->Count - 100 : 0, todo = 0, done = 0;
    for (ULONG i = first; i < u->Count; i++) if (!HaveUid(known, u->Uids[i])) todo++;
    WCHAR inbox[260];
    FolderPath(F_INBOX, inbox, ARRAYSIZE(inbox));
    for (ULONG i = first; i < u->Count; i++) {
        if (HaveUid(known, u->Uids[i])) continue;
        Say("Receiving message %lu of %lu...", ++done, todo);
        FETCHED f = { 0 };
        BOOLEAN r = ImapCmd(c, last, sizeof(last), OnFetch, &f, "UID FETCH %lu (FLAGS BODY.PEEK[])", u->Uids[i]);
        if (r && f.Got) { StoreMessage(inbox, f.Data, f.Len, NULL, f.Seen); NetNew++; }
        if (f.Data) ExFreePool(f.Data);
        if (!r) { Say("Receiving reported an error: %s.", last); break; }
        OfcPrintf(&add, "%lu\n", u->Uids[i]);
    }
    ImapCmd(c, NULL, 0, NULL, NULL, "LOGOUT");
    if (add.Len) {
        OFC_BUF all = { 0 };
        if (known) OfcPuts(&all, known + 1);
        OfcPut(&all, add.Data, add.Len);
        if (all.Data) IoWriteWholeFile(kp, all.Data, all.Len);
        OfcBufFree(&all);
    }
    ok = TRUE;
out:
    if (c) { ConnClose(c); ExFreePool(c); }
    if (u) ExFreePool(u);
    if (known) ExFreePool(known);
    OfcBufFree(&add);
    return ok;
}

static VOID Worker(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    ULONG sent = 0;
    BOOLEAN ok = TRUE;
    NetNew = 0;
    if (JobSend) ok = DoSend(&sent);
    CHAR sendMsg[200];
    _snprintf(sendMsg, sizeof(sendMsg), "%s", NetStatus);
    if (JobReceive && (ok || !JobTest)) ok = DoReceive() && ok;
    if (ok && !JobTest) {
        if (sent && NetNew) Say("Sent %lu and received %lu messages.", sent, NetNew);
        else if (sent) Say(sent == 1 ? "Sent 1 message." : "Sent %lu messages.", sent);
        else if (NetNew) Say(NetNew == 1 ? "Received 1 new message." : "Received %lu new messages.", NetNew);
        else Say("Send/Receive is done: no new messages.");
    } else if (!ok && JobSend && JobReceive && strncmp(NetStatus, "Sending", 7) && !strncmp(sendMsg, "Sending reported", 16)) _snprintf(NetStatus, sizeof(NetStatus), "%s", sendMsg);
    NetDone = 1;
    NetBusy = 0;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

BOOLEAN NetStart(BOOLEAN Send, BOOLEAN Receive, BOOLEAN TestOnly)
{
    if (NetBusy) return FALSE;
    NetBusy = 1;
    NetDone = 0;
    JobSend = Send; JobReceive = Receive; JobTest = TestOnly;
    NetTesting = TestOnly;
    JobAcct = Acct;
    Say("Send/Receive...");
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, Worker, NULL, 8, "Apex Mail Send/Receive"))) { NetBusy = 0; Say("Send/Receive couldn't start."); NetDone = 1; return FALSE; }
    return TRUE;
}
