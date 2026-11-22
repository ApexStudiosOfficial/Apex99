/*
 * mailstore.c - Apex Mail's message store, MIME, local delivery, and the calendar,
 * contacts and tasks files.
 *
 * Everything is in AppData\Apex Mail: a folder for each mail folder holding one .eml file per
 * message (plain RFC 5322, so any mail program can read them) and flags.txt for which are
 * read or flagged; account.ini; calendar.txt, contacts.txt and tasks.txt.
 */
#include "mail.h"

const PCSTR FolderNames[F_COUNT] = { "Inbox", "Drafts", "Sent Items", "Deleted Items", "Outbox", "Junk E-mail" };
const PCWSTR FolderDirs[F_COUNT] = { L"Inbox", L"Drafts", L"Sent Items", L"Deleted Items", L"Outbox", L"Junk E-mail" };

WCHAR StoreRoot[260];
BOOLEAN StoreOk;
ACCOUNT Acct;

/* ------------------------------------------------------------ the store */
static BOOLEAN UserStore(PCSTR UserFolder, PWCHAR Out, ULONG Chars)
{
    WCHAR u[64];
    RtlAnsiToUnicode(u, ARRAYSIZE(u), UserFolder);
    _snwprintf(Out, Chars, L"C:\\Users\\%s\\AppData\\Apex Mail", u);
    return TRUE;
}
static VOID MakeTree(PCWSTR Root)
{
    /* AppData\Apex Mail and its folders */
    WCHAR p[260];
    wcsncpy(p, Root, 259);
    p[259] = 0;
    for (PWCHAR s = p + 3; *s; s++) if (*s == '\\') { *s = 0; OfcMakeFolder(p); *s = '\\'; }
    OfcMakeFolder(p);
    for (ULONG f = 0; f < F_COUNT; f++) { WCHAR d[260]; ShJoinPath(d, ARRAYSIZE(d), Root, FolderDirs[f]); OfcMakeFolder(d); }
}
BOOLEAN StoreInit(VOID)
{
    WCHAR app[260];
    if (!ShGetUserFolder(L"AppData", app, ARRAYSIZE(app), TRUE)) { StoreOk = FALSE; return FALSE; }
    ShJoinPath(StoreRoot, ARRAYSIZE(StoreRoot), app, L"Apex Mail");
    MakeTree(StoreRoot);
    StoreOk = TRUE;
    return TRUE;
}
VOID FolderPath(ULONG Folder, PWCHAR Out, ULONG Chars) { ShJoinPath(Out, Chars, StoreRoot, FolderDirs[Folder % F_COUNT]); }

VOID NewFileName(PWCHAR Out, ULONG Chars)
{
    static ULONG n;
    _snwprintf(Out, Chars, L"m%08lX%04lX.eml", (ULONG)ShTicks() ^ (ULONG)(OfcToday() << 12), ++n & 0xFFFF);
}
BOOLEAN StoreMessage(PCWSTR Dir, PCSTR Data, ULONG Len, PWCHAR NameOut, BOOLEAN Read)
{
    WCHAR name[48], path[300];
    NewFileName(name, ARRAYSIZE(name));
    ShJoinPath(path, ARRAYSIZE(path), Dir, name);
    if (!NT_SUCCESS(IoWriteWholeFile(path, (PVOID)Data, Len))) return FALSE;
    if (NameOut) wcscpy(NameOut, name);
    if (Read) {
        /* mark it read in that folder's flags.txt */
        WCHAR fl[300];
        ShJoinPath(fl, ARRAYSIZE(fl), Dir, L"flags.txt");
        PVOID old = NULL;
        ULONG n = 0;
        IoReadWholeFile(fl, &old, &n);
        OFC_BUF b = { 0 };
        if (old) { OfcPut(&b, old, n); ExFreePool(old); }
        CHAR nm[48];
        ShUtf16ToUtf8(nm, sizeof(nm), name, (ULONG)wcslen(name));
        OfcPrintf(&b, "%s\tR\r\n", nm);
        if (b.Data) IoWriteWholeFile(fl, b.Data, b.Len);
        OfcBufFree(&b);
    }
    return TRUE;
}

typedef struct { MSGHDR *List; ULONG Count, Cap; PCWSTR Dir; } LOADCTX;
static VOID EachMessage(PVOID Ctx, PCWSTR Name, BOOLEAN Folder, ULONGLONG Size, LONGLONG Written)
{
    UNREFERENCED_PARAMETER(Written);
    LOADCTX *c = Ctx;
    if (Folder || !OfcHasExt(Name, L".eml") || wcslen(Name) >= 48) return;
    if (c->Count >= c->Cap) {
        ULONG cap = c->Cap * 2 + 32;
        MSGHDR *n = OfcAlloc(cap * sizeof(MSGHDR));
        if (!n) return;
        if (c->List) { memcpy(n, c->List, c->Count * sizeof(MSGHDR)); ExFreePool(c->List); }
        c->List = n; c->Cap = cap;
    }
    MSGHDR *h = &c->List[c->Count];
    memset(h, 0, sizeof(*h));
    wcscpy(h->File, Name);
    h->Size = (ULONG)Size;
    /* only the headers are needed: the first 16 KB is plenty */
    WCHAR path[300];
    ShJoinPath(path, ARRAYSIZE(path), c->Dir, Name);
    PVOID data;
    ULONG len;
    if (!NT_SUCCESS(IoReadWholeFile(path, &data, &len))) return;
    ParseHeaders(data, MIN(len, 16384u), h);
    ExFreePool(data);
    c->Count++;
}
static int Newer(MSGHDR *a, MSGHDR *b) { if (a->Day != b->Day) return a->Day > b->Day; return a->Minute > b->Minute; }
ULONG LoadFolder(ULONG Folder, MSGHDR **List)
{
    WCHAR dir[260];
    FolderPath(Folder, dir, ARRAYSIZE(dir));
    LOADCTX c = { NULL, 0, 0, dir };
    *List = NULL;
    if (!StoreOk) return 0;
    OfcListFolder(dir, EachMessage, &c);
    /* the flags */
    WCHAR fl[300];
    ShJoinPath(fl, ARRAYSIZE(fl), dir, L"flags.txt");
    OFC_LINES L;
    if (OfcLinesOpen(&L, fl)) {
        PCHAR line;
        while ((line = OfcNextLine(&L)) != NULL) {
            PCHAR p = line, name = OfcField(&p), flags = OfcField(&p);
            WCHAR w[48];
            OfcToWide(w, 48, name, (ULONG)strlen(name));
            for (ULONG i = 0; i < c.Count; i++) if (!_wcsicmp(c.List[i].File, w)) { c.List[i].Read = strchr(flags, 'R') != NULL; c.List[i].Flag = strchr(flags, 'F') != NULL; }
        }
        OfcLinesClose(&L);
    }
    if (Folder != F_INBOX && Folder != F_JUNK) for (ULONG i = 0; i < c.Count; i++) c.List[i].Read = TRUE;   /* what you wrote yourself isn't unread */
    /* newest first */
    for (ULONG i = 1; i < c.Count; i++) {
        MSGHDR t = c.List[i];
        ULONG k = i;
        while (k > 0 && Newer(&t, &c.List[k - 1])) { c.List[k] = c.List[k - 1]; k--; }
        c.List[k] = t;
    }
    *List = c.List;
    return c.Count;
}
VOID SaveFlags(ULONG Folder, MSGHDR *List, ULONG Count)
{
    WCHAR dir[260], fl[300];
    FolderPath(Folder, dir, ARRAYSIZE(dir));
    ShJoinPath(fl, ARRAYSIZE(fl), dir, L"flags.txt");
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < Count; i++) {
        if (!List[i].Read && !List[i].Flag) continue;
        CHAR nm[64];
        ShUtf16ToUtf8(nm, sizeof(nm), List[i].File, (ULONG)wcslen(List[i].File));
        OfcPrintf(&b, "%s\t%s%s\r\n", nm, List[i].Read ? "R" : "", List[i].Flag ? "F" : "");
    }
    IoWriteWholeFile(fl, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
}
ULONG UnreadCount(ULONG Folder)
{
    MSGHDR *l;
    ULONG n = LoadFolder(Folder, &l), u = 0;
    for (ULONG i = 0; i < n; i++) if (!l[i].Read) u++;
    if (l) ExFreePool(l);
    return u;
}
BOOLEAN MoveMessage(ULONG From, PCWSTR File, ULONG To)
{
    WCHAR a[260], b[260], pa[300], pb[300];
    FolderPath(From, a, ARRAYSIZE(a));
    FolderPath(To, b, ARRAYSIZE(b));
    ShJoinPath(pa, ARRAYSIZE(pa), a, File);
    ShJoinPath(pb, ARRAYSIZE(pb), b, File);
    if (!NT_SUCCESS(OfcCopyFile(pa, pb))) return FALSE;
    OfcDeleteFile(pa);
    return TRUE;
}

/* ------------------------------------------------------------ the account: account.ini */
static VOID Scramble(PCSTR In, PCHAR Out, ULONG Size, BOOLEAN Encode)
{
    /* not encryption: just so the password isn't sitting there in plain text */
    static const CHAR key[] = "ApexMail-2010";
    if (Encode) {
        UCHAR t[128];
        ULONG n = (ULONG)MIN(strlen(In), sizeof(t));
        for (ULONG i = 0; i < n; i++) t[i] = (UCHAR)In[i] ^ (UCHAR)key[i % (sizeof(key) - 1)];
        OFC_BUF b = { 0 };
        OfcBase64(&b, t, n);
        _snprintf(Out, Size, "%.*s", (int)b.Len, b.Data ? b.Data : "");
        OfcBufFree(&b);
    } else {
        UCHAR t[160];
        ULONG n = OfcUnbase64(In, t, sizeof(t) - 1);
        for (ULONG i = 0; i < n; i++) t[i] ^= (UCHAR)key[i % (sizeof(key) - 1)];
        t[n] = 0;
        _snprintf(Out, Size, "%s", (PCHAR)t);
    }
}
static VOID AcctPath(PWCHAR Out, ULONG Chars) { ShJoinPath(Out, Chars, StoreRoot, L"account.ini"); }
VOID AcctLoad(VOID)
{
    memset(&Acct, 0, sizeof(Acct));
    _snprintf(Acct.Name, sizeof(Acct.Name), "%s", ShUserName[0] ? ShUserName : "Me");
    Acct.ImapPort = 993;
    Acct.SmtpPort = 465;
    WCHAR p[300];
    AcctPath(p, ARRAYSIZE(p));
    OFC_LINES L;
    if (!StoreOk || !OfcLinesOpen(&L, p)) return;
    PCHAR line;
    while ((line = OfcNextLine(&L)) != NULL) {
        PCHAR eq = strchr(line, '=');
        if (!eq) continue;
        *eq++ = 0;
        if (!strcmp(line, "name")) _snprintf(Acct.Name, sizeof(Acct.Name), "%s", eq);
        else if (!strcmp(line, "email")) _snprintf(Acct.Email, sizeof(Acct.Email), "%s", eq);
        else if (!strcmp(line, "imap")) _snprintf(Acct.ImapHost, sizeof(Acct.ImapHost), "%s", eq);
        else if (!strcmp(line, "smtp")) _snprintf(Acct.SmtpHost, sizeof(Acct.SmtpHost), "%s", eq);
        else if (!strcmp(line, "user")) _snprintf(Acct.User, sizeof(Acct.User), "%s", eq);
        else if (!strcmp(line, "password")) Scramble(eq, Acct.Password, sizeof(Acct.Password), FALSE);
        else if (!strcmp(line, "imapport")) { ULONG v = 0; for (PCHAR q = eq; isdigit_(*q); q++) v = v * 10 + (ULONG)(*q - '0'); if (v && v < 65536) Acct.ImapPort = (USHORT)v; }
        else if (!strcmp(line, "smtpport")) { ULONG v = 0; for (PCHAR q = eq; isdigit_(*q); q++) v = v * 10 + (ULONG)(*q - '0'); if (v && v < 65536) Acct.SmtpPort = (USHORT)v; }
    }
    OfcLinesClose(&L);
}
BOOLEAN AcctSave(VOID)
{
    CHAR pw[256];
    Scramble(Acct.Password, pw, sizeof(pw), TRUE);
    OFC_BUF b = { 0 };
    OfcPrintf(&b, "name=%s\r\nemail=%s\r\nimap=%s\r\nimapport=%u\r\nsmtp=%s\r\nsmtpport=%u\r\nuser=%s\r\npassword=%s\r\n", Acct.Name, Acct.Email, Acct.ImapHost, Acct.ImapPort,
              Acct.SmtpHost, Acct.SmtpPort, Acct.User, pw);
    WCHAR p[300];
    AcctPath(p, ARRAYSIZE(p));
    NTSTATUS st = b.Data ? IoWriteWholeFile(p, b.Data, b.Len) : STATUS_NO_MEMORY;
    OfcBufFree(&b);
    return NT_SUCCESS(st);
}
BOOLEAN AcctConfigured(VOID) { return Acct.Email[0] && (Acct.ImapHost[0] || Acct.SmtpHost[0]); }
static VOID LocalDomain(PCHAR Out, ULONG Size)
{
    _snprintf(Out, Size, "%s", ShComputerName[0] ? ShComputerName : "apexos");
    for (PCHAR p = Out; *p; p++) { *p = (CHAR)tolower_(*p); if (*p == ' ') *p = '-'; }
}
VOID MyAddress(PCHAR Out, ULONG Size)
{
    if (Acct.Email[0]) { _snprintf(Out, Size, "%s <%s>", Acct.Name, Acct.Email); return; }
    CHAR dom[64], user[64];
    LocalDomain(dom, sizeof(dom));
    _snprintf(user, sizeof(user), "%s", ShUserFolder[0] ? ShUserFolder : ShUserName[0] ? ShUserName : "me");
    for (PCHAR p = user; *p; p++) { *p = (CHAR)tolower_(*p); if (*p == ' ') *p = '.'; }
    _snprintf(Out, Size, "%s <%s@%s>", Acct.Name, user, dom);
}

/* ------------------------------------------------------------ local mail */
BOOLEAN IsLocalAddress(PCSTR Addr, PWCHAR InboxOut, ULONG Chars)
{
    CHAR a[160], local[96], dom[96], mine[64];
    AddressOnly(Addr, a, sizeof(a));
    PCHAR at = strchr(a, '@');
    _snprintf(local, sizeof(local), "%.*s", at ? (int)(at - a) : (int)strlen(a), a);
    _snprintf(dom, sizeof(dom), "%s", at ? at + 1 : "");
    LocalDomain(mine, sizeof(mine));
    if (dom[0] && OfcStrICmp(dom, mine) && OfcStrICmp(dom, "local") && OfcStrICmp(dom, "localhost")) return FALSE;
    for (PCHAR p = local; *p; p++) if (*p == '.') *p = ' ';
    for (ULONG i = 0; i < ShAccountCount && i < SH_MAX_ACCOUNTS; i++) {
        if (OfcStrICmp(ShAccounts[i].Name, local) && OfcStrICmp(ShAccounts[i].Folder, local)) continue;
        if (InboxOut) { WCHAR root[260]; UserStore(ShAccounts[i].Folder, root, ARRAYSIZE(root)); ShJoinPath(InboxOut, Chars, root, L"Inbox"); }
        return TRUE;
    }
    /* with no accounts set up (the disc), the one user is everyone */
    if (!ShAccountCount && !dom[0]) { if (InboxOut) { WCHAR d[260]; FolderPath(F_INBOX, d, ARRAYSIZE(d)); wcsncpy(InboxOut, d, Chars - 1); } return TRUE; }
    return FALSE;
}
BOOLEAN DeliverLocal(PCSTR Addr, PCSTR Data, ULONG Len)
{
    WCHAR inbox[260];
    if (!IsLocalAddress(Addr, inbox, ARRAYSIZE(inbox))) return FALSE;
    /* their store may not be there yet */
    WCHAR root[260];
    wcscpy(root, inbox);
    PWCHAR sl = wcsrchr(root, '\\');
    if (sl) { *sl = 0; MakeTree(root); }
    return StoreMessage(inbox, Data, Len, NULL, FALSE);
}

/* ------------------------------------------------------------ MIME: headers */
static int Hex(CHAR c) { return c >= '0' && c <= '9' ? c - '0' : (c | 32) >= 'a' && (c | 32) <= 'f' ? (c | 32) - 'a' + 10 : -1; }
/* Latin-1 bytes to UTF-8 */
static ULONG Latin1(PCSTR In, ULONG n, PCHAR Out, ULONG Size)
{
    ULONG o = 0;
    for (ULONG i = 0; i < n && o + 3 < Size; i++) {
        UCHAR c = (UCHAR)In[i];
        if (c < 0x80) Out[o++] = (CHAR)c;
        else { Out[o++] = (CHAR)(0xC0 | (c >> 6)); Out[o++] = (CHAR)(0x80 | (c & 0x3F)); }
    }
    Out[o] = 0;
    return o;
}
static BOOLEAN IsUtf8(PCSTR s, ULONG n)
{
    for (ULONG i = 0; i < n;) {
        UCHAR c = (UCHAR)s[i];
        ULONG k = c < 0x80 ? 0 : (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : 99;
        if (k == 99 || i + k >= n + (k ? 0 : 1)) return FALSE;
        for (ULONG j = 1; j <= k; j++) if (((UCHAR)s[i + j] & 0xC0) != 0x80) return FALSE;
        i += k + 1;
    }
    return TRUE;
}
static ULONG QpDecode(PCSTR In, ULONG n, PCHAR Out, BOOLEAN Header)
{
    ULONG o = 0;
    for (ULONG i = 0; i < n; i++) {
        if (In[i] == '=' && i + 2 < n + 0 && Hex(In[i + 1]) >= 0 && Hex(In[i + 2]) >= 0) { Out[o++] = (CHAR)(Hex(In[i + 1]) * 16 + Hex(In[i + 2])); i += 2; }
        else if (In[i] == '=' && i + 1 < n && (In[i + 1] == '\r' || In[i + 1] == '\n')) { i++; if (In[i] == '\r' && i + 1 < n && In[i + 1] == '\n') i++; }
        else if (Header && In[i] == '_') Out[o++] = ' ';
        else Out[o++] = In[i];
    }
    Out[o] = 0;
    return o;
}
/* =?charset?B?...?= and =?charset?Q?...?= */
static VOID DecodeWords(PCSTR In, PCHAR Out, ULONG Size)
{
    ULONG o = 0;
    BOOLEAN lastWord = FALSE;
    for (PCSTR p = In; *p && o + 1 < Size;) {
        if (p[0] == '=' && p[1] == '?') {
            PCSTR cs = p + 2, q1 = strchr(cs, '?');
            if (q1 && (q1[1] == 'B' || q1[1] == 'b' || q1[1] == 'Q' || q1[1] == 'q') && q1[2] == '?') {
                PCSTR text = q1 + 3, end = strstr(text, "?=");
                if (end) {
                    CHAR raw[512], dec[600];
                    ULONG rn = MIN((ULONG)(end - text), (ULONG)sizeof(raw) - 1);
                    memcpy(raw, text, rn); raw[rn] = 0;
                    ULONG dn = (q1[1] | 32) == 'b' ? OfcUnbase64(raw, (PUCHAR)dec, sizeof(dec) - 1) : QpDecode(raw, rn, dec, TRUE);
                    dec[dn] = 0;
                    BOOLEAN utf = !_strnicmp(cs, "utf-8", 5) || !_strnicmp(cs, "us-ascii", 8);
                    CHAR conv[1200];
                    if (!utf && !IsUtf8(dec, dn)) Latin1(dec, dn, conv, sizeof(conv)); else _snprintf(conv, sizeof(conv), "%s", dec);
                    for (PCSTR c = conv; *c && o + 1 < Size; c++) Out[o++] = *c;
                    p = end + 2;
                    lastWord = TRUE;
                    continue;
                }
            }
        }
        /* white space between two encoded words goes */
        if (lastWord && (*p == ' ' || *p == '\t')) {
            PCSTR q = p;
            while (*q == ' ' || *q == '\t') q++;
            if (q[0] == '=' && q[1] == '?') { p = q; continue; }
        }
        lastWord = FALSE;
        Out[o++] = *p++;
    }
    Out[o] = 0;
    if (!IsUtf8(Out, o)) { CHAR t[1200]; Latin1(Out, o, t, sizeof(t)); _snprintf(Out, Size, "%s", t); }
}
/* the end of the header block */
static ULONG HeaderEnd(PCSTR d, ULONG n)
{
    for (ULONG i = 0; i + 1 < n; i++) {
        if (d[i] == '\n' && d[i + 1] == '\n') return i + 2;
        if (d[i] == '\n' && d[i + 1] == '\r' && i + 2 < n && d[i + 2] == '\n') return i + 3;
    }
    return n;
}
BOOLEAN HeaderValue(PCSTR d, ULONG n, PCSTR Name, PCHAR Out, ULONG Size)
{
    ULONG end = HeaderEnd(d, n), nl = (ULONG)strlen(Name);
    Out[0] = 0;
    for (ULONG i = 0; i < end;) {
        /* a header starts at the start of a line */
        if (i + nl < end && !_strnicmp(d + i, Name, nl) && d[i + nl] == ':') {
            ULONG k = i + nl + 1, o = 0;
            CHAR raw[2048];
            while (k < end) {
                if (d[k] == '\r') { k++; continue; }
                if (d[k] == '\n') { if (k + 1 < end && (d[k + 1] == ' ' || d[k + 1] == '\t')) { k++; continue; } break; }
                if (o + 1 < sizeof(raw)) raw[o++] = d[k];
                k++;
            }
            raw[o] = 0;
            PCHAR r = raw;
            while (*r == ' ' || *r == '\t') r++;
            DecodeWords(r, Out, Size);
            return TRUE;
        }
        while (i < end && d[i] != '\n') i++;
        i++;
    }
    return FALSE;
}
static const PCSTR Months[12] = { "Jan", "Feb", "Mar", "Apr", "May", "Jun", "Jul", "Aug", "Sep", "Oct", "Nov", "Dec" };
static const PCSTR Days[7] = { "Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat" };
VOID DateHeader(LONG Day, LONG Minute, PCHAR Out, ULONG Size)
{
    LONG y, m, d;
    OfcDateParts(Day, &y, &m, &d);
    _snprintf(Out, Size, "%s, %ld %s %ld %02ld:%02ld:00 +0000", Days[OfcWeekday(Day)], d, Months[(m - 1) % 12], y, Minute / 60, Minute % 60);
}
BOOLEAN ParseDateHeader(PCSTR s, PLONG Day, PLONG Minute)
{
    /* "Wed, 11 Nov 2026 17:30:00 +0000": the weekday is optional */
    PCSTR p = s;
    while (*p && !isdigit_(*p)) p++;
    LONG d = 0, y = 0, hh = 0, mm = 0, m = 0;
    while (isdigit_(*p)) d = d * 10 + (*p++ - '0');
    while (*p == ' ') p++;
    for (int i = 0; i < 12; i++) if (!_strnicmp(p, Months[i], 3)) m = i + 1;
    while (*p && *p != ' ') p++;
    while (*p == ' ') p++;
    while (isdigit_(*p)) y = y * 10 + (*p++ - '0');
    if (y < 100) y += y < 70 ? 2000 : 1900;
    while (*p == ' ') p++;
    while (isdigit_(*p)) hh = hh * 10 + (*p++ - '0');
    if (*p == ':') { p++; while (isdigit_(*p)) mm = mm * 10 + (*p++ - '0'); }
    if (!m || !d || !y) return FALSE;
    *Day = OfcDateMake(y, m, d);
    *Minute = CLAMP(hh * 60 + mm, 0, 1439);
    return *Day != 0;
}
VOID AddressOnly(PCSTR In, PCHAR Out, ULONG Size)
{
    PCSTR lt = strchr(In, '<');
    if (lt) { PCSTR gt = strchr(lt, '>'); _snprintf(Out, Size, "%.*s", gt ? (int)(gt - lt - 1) : (int)strlen(lt + 1), lt + 1); }
    else _snprintf(Out, Size, "%s", In);
    /* trimmed */
    PCHAR s = Out;
    while (*s == ' ') s++;
    if (s != Out) memmove(Out, s, strlen(s) + 1);
    ULONG n = (ULONG)strlen(Out);
    while (n && (Out[n - 1] == ' ' || Out[n - 1] == '\r')) Out[--n] = 0;
}
VOID DisplayName(PCSTR In, PCHAR Out, ULONG Size)
{
    PCSTR lt = strchr(In, '<');
    if (!lt || lt == In) { AddressOnly(In, Out, Size); return; }
    _snprintf(Out, Size, "%.*s", (int)(lt - In), In);
    ULONG n = (ULONG)strlen(Out);
    while (n && Out[n - 1] == ' ') Out[--n] = 0;
    if (Out[0] == '"' && n > 1 && Out[n - 1] == '"') { Out[n - 1] = 0; memmove(Out, Out + 1, n - 1); }
}
ULONG SplitAddresses(PCSTR List, CHAR Out[][160], ULONG Max)
{
    ULONG n = 0;
    BOOLEAN quote = FALSE;
    CHAR cur[160];
    ULONG o = 0;
    for (PCSTR p = List;; p++) {
        if (*p == '"') quote = !quote;
        if (!*p || ((*p == ',' || *p == ';') && !quote)) {
            cur[o] = 0;
            PCHAR s = cur;
            while (*s == ' ') s++;
            if (*s && n < Max) _snprintf(Out[n++], 160, "%s", s);
            o = 0;
            if (!*p) break;
            continue;
        }
        if (o + 1 < sizeof(cur)) cur[o++] = *p;
    }
    return n;
}
VOID ParseHeaders(PCSTR d, ULONG n, MSGHDR *h)
{
    CHAR v[512];
    HeaderValue(d, n, "From", h->From, sizeof(h->From));
    HeaderValue(d, n, "To", h->To, sizeof(h->To));
    HeaderValue(d, n, "Cc", h->Cc, sizeof(h->Cc));
    if (!HeaderValue(d, n, "Subject", h->Subject, sizeof(h->Subject))) h->Subject[0] = 0;
    h->Day = 0; h->Minute = 0;
    if (HeaderValue(d, n, "Date", v, sizeof(v))) ParseDateHeader(v, &h->Day, &h->Minute);
    if (HeaderValue(d, n, "Content-Type", v, sizeof(v)) && !_strnicmp(v, "multipart/mixed", 15)) h->Attach = TRUE;
}

/* ------------------------------------------------------------ MIME: bodies */
static VOID Param(PCSTR Header, PCSTR Name, PCHAR Out, ULONG Size)
{
    Out[0] = 0;
    ULONG nl = (ULONG)strlen(Name);
    for (PCSTR p = Header; *p; p++) {
        if ((p == Header || p[-1] == ';' || p[-1] == ' ' || p[-1] == '\t') && !_strnicmp(p, Name, nl) && p[nl] == '=') {
            p += nl + 1;
            if (*p == '"') { p++; PCSTR e = strchr(p, '"'); _snprintf(Out, Size, "%.*s", e ? (int)(e - p) : (int)strlen(p), p); }
            else { ULONG k = 0; while (p[k] && p[k] != ';' && p[k] != ' ' && p[k] != '\r') k++; _snprintf(Out, Size, "%.*s", (int)k, p); }
            return;
        }
    }
}
static VOID HtmlToText(PCHAR s)
{
    /* tags out, <br> and </p> as new lines, the common entities, and no script or style */
    PCHAR o = s;
    BOOLEAN skip = FALSE;
    for (PCHAR p = s; *p;) {
        if (*p == '<') {
            PCHAR e = strchr(p, '>');
            if (!e) break;
            if (!_strnicmp(p, "<br", 3) || !_strnicmp(p, "</p", 3) || !_strnicmp(p, "</div", 5) || !_strnicmp(p, "</tr", 4) || !_strnicmp(p, "</h", 3) || !_strnicmp(p, "<li", 3)) *o++ = '\n';
            if (!_strnicmp(p, "<style", 6) || !_strnicmp(p, "<script", 7) || !_strnicmp(p, "<head", 5)) skip = TRUE;
            if (!_strnicmp(p, "</style", 7) || !_strnicmp(p, "</script", 8) || !_strnicmp(p, "</head", 6)) skip = FALSE;
            p = e + 1;
            continue;
        }
        if (skip) { p++; continue; }
        if (*p == '&') {
            static const struct { PCSTR E; PCSTR R; } ents[] = { { "&amp;", "&" }, { "&lt;", "<" }, { "&gt;", ">" }, { "&quot;", "\"" }, { "&nbsp;", " " }, { "&#39;", "'" }, { "&apos;", "'" } };
            BOOLEAN done = FALSE;
            for (ULONG i = 0; i < ARRAYSIZE(ents) && !done; i++) {
                ULONG l = (ULONG)strlen(ents[i].E);
                if (!_strnicmp(p, ents[i].E, l)) { for (PCSTR r = ents[i].R; *r; r++) *o++ = *r; p += l; done = TRUE; }
            }
            if (done) continue;
        }
        if (*p == '\r') { p++; continue; }
        if (*p == '\n' || *p == '\t') { if (o > s && o[-1] != ' ' && o[-1] != '\n') *o++ = ' '; p++; continue; }
        *o++ = *p++;
    }
    *o = 0;
    /* no more than one blank line in a row */
    PCHAR r = s, w = s;
    int nls = 0;
    for (; *r; r++) { if (*r == '\n') { if (++nls > 2) continue; } else if (*r != ' ') nls = 0; *w++ = *r; }
    *w = 0;
}
static PCHAR Decode(PCSTR Body, ULONG n, PCSTR Encoding, PCSTR Charset, PULONG OutLen, BOOLEAN Binary)
{
    PCHAR out = ExAllocatePoolWithTag(NonPagedPool, n * 2 + 8, 'lmPA');
    if (!out) return NULL;
    ULONG len;
    if (!_strnicmp(Encoding, "base64", 6)) {
        PCHAR t = OfcStrDupN(Body, n);
        len = t ? OfcUnbase64(t, (PUCHAR)out, n + 4) : 0;
        if (t) ExFreePool(t);
    } else if (!_strnicmp(Encoding, "quoted-printable", 16)) len = QpDecode(Body, n, out, FALSE);
    else { memcpy(out, Body, n); len = n; }
    out[len] = 0;
    if (!Binary && !IsUtf8(out, len) && _strnicmp(Charset, "utf-8", 5)) {
        PCHAR u = ExAllocatePoolWithTag(NonPagedPool, len * 2 + 4, 'lmPA');
        if (u) { len = Latin1(out, len, u, len * 2 + 4); ExFreePool(out); out = u; }
    }
    if (!Binary) {
        /* CRLF to LF */
        ULONG w = 0;
        for (ULONG r = 0; r < len; r++) if (out[r] != '\r') out[w++] = out[r];
        out[w] = 0;
        len = w;
    }
    *OutLen = len;
    return out;
}
/* one MIME part (headers and body): the text goes in b->Text, files in b->Att */
static VOID Part(PCSTR d, ULONG n, MSGBODY *b, int Depth, BOOLEAN *GotPlain)
{
    CHAR ct[512], enc[64], disp[512], cs[64], name[160], bound[160];
    if (!HeaderValue(d, n, "Content-Type", ct, sizeof(ct))) strcpy(ct, "text/plain");
    if (!HeaderValue(d, n, "Content-Transfer-Encoding", enc, sizeof(enc))) strcpy(enc, "7bit");
    HeaderValue(d, n, "Content-Disposition", disp, sizeof(disp));
    Param(ct, "charset", cs, sizeof(cs));
    ULONG hb = HeaderEnd(d, n);
    PCSTR body = d + hb;
    ULONG bn = n - hb;
    if (!_strnicmp(ct, "multipart/", 10) && Depth < 6) {
        Param(ct, "boundary", bound, sizeof(bound));
        if (!bound[0]) return;
        CHAR delim[170];
        _snprintf(delim, sizeof(delim), "--%s", bound);
        ULONG dl = (ULONG)strlen(delim);
        PCSTR start = NULL;
        for (ULONG i = 0; i + dl <= bn; i++) {
            if ((i == 0 || body[i - 1] == '\n') && !memcmp(body + i, delim, dl)) {
                if (start) {
                    ULONG len = (ULONG)(body + i - start);
                    while (len && (start[len - 1] == '\n' || start[len - 1] == '\r')) len--;
                    Part(start, len, b, Depth + 1, GotPlain);
                }
                if (i + dl + 1 < bn && body[i + dl] == '-' && body[i + dl + 1] == '-') break;
                while (i < bn && body[i] != '\n') i++;
                start = body + i + 1;
            }
        }
        return;
    }
    Param(disp, "filename", name, sizeof(name));
    if (!name[0]) Param(ct, "name", name, sizeof(name));
    BOOLEAN isAttach = !_strnicmp(disp, "attachment", 10) || (name[0] && _strnicmp(ct, "text/", 5));
    if (isAttach) {
        if (b->AttCount >= ARRAYSIZE(b->Att)) return;
        ATTACH *a = &b->Att[b->AttCount];
        ULONG len;
        a->Data = (PUCHAR)Decode(body, bn, enc, "", &len, TRUE);
        if (!a->Data) return;
        a->Len = len;
        _snprintf(a->Name, sizeof(a->Name), "%s", name[0] ? name : "attachment");
        b->AttCount++;
        return;
    }
    BOOLEAN plain = !_strnicmp(ct, "text/plain", 10), html = !_strnicmp(ct, "text/html", 9);
    if (!plain && !html) return;
    if (*GotPlain && html) return;                        /* the plain version wins */
    ULONG len;
    PCHAR t = Decode(body, bn, enc, cs, &len, FALSE);
    if (!t) return;
    if (html) HtmlToText(t);
    if (b->Text && plain && !*GotPlain) { ExFreePool(b->Text); b->Text = NULL; }  /* replaces an HTML one */
    if (!b->Text) { b->Text = t; if (plain) *GotPlain = TRUE; }
    else ExFreePool(t);
}
BOOLEAN ParseBody(PCSTR Data, ULONG Len, MSGBODY *b)
{
    memset(b, 0, sizeof(*b));
    BOOLEAN plain = FALSE;
    Part(Data, Len, b, 0, &plain);
    if (!b->Text) b->Text = OfcStrDup("");
    return b->Text != NULL;
}
VOID FreeBody(MSGBODY *b)
{
    if (b->Text) ExFreePool(b->Text);
    for (ULONG i = 0; i < b->AttCount; i++) if (b->Att[i].Data) ExFreePool(b->Att[i].Data);
    memset(b, 0, sizeof(*b));
}
/* a header value with words that aren't ASCII encoded */
static BOOLEAN strpbrk_(PCSTR s) { for (; *s; s++) if (*s == ',' || *s == ';' || *s == '"' || *s == '.' || *s == '@') return TRUE; return FALSE; }
static VOID PutHeader(OFC_BUF *b, PCSTR Name, PCSTR Value)
{
    BOOLEAN ascii = TRUE;
    for (PCSTR p = Value; *p; p++) if ((UCHAR)*p >= 0x80) ascii = FALSE;
    OfcPrintf(b, "%s: ", Name);
    if (ascii) OfcPuts(b, Value);
    else { OfcPuts(b, "=?utf-8?B?"); OfcBase64(b, (const UCHAR *)Value, (ULONG)strlen(Value)); OfcPuts(b, "?="); }
    OfcPuts(b, "\r\n");
}
/* an address list: only the names get encoded, never the addresses */
static VOID PutAddrs(OFC_BUF *b, PCSTR Name, PCSTR Value)
{
    CHAR list[48][160];
    ULONG n = SplitAddresses(Value, list, 48);
    OfcPrintf(b, "%s: ", Name);
    for (ULONG i = 0; i < n; i++) {
        CHAR nm[160], ad[160];
        PCSTR lt = strchr(list[i], '<');
        DisplayName(list[i], nm, sizeof(nm));
        AddressOnly(list[i], ad, sizeof(ad));
        if (i) OfcPuts(b, ",\r\n ");
        if (!lt || !nm[0] || !strcmp(nm, ad)) { OfcPuts(b, ad); continue; }
        BOOLEAN ascii = TRUE;
        for (PCSTR p = nm; *p; p++) if ((UCHAR)*p >= 0x80) ascii = FALSE;
        if (ascii) { BOOLEAN q = strpbrk_(nm); OfcPrintf(b, q ? "\"%s\" <%s>" : "%s <%s>", nm, ad); }
        else { OfcPuts(b, "=?utf-8?B?"); OfcBase64(b, (const UCHAR *)nm, (ULONG)strlen(nm)); OfcPrintf(b, "?= <%s>", ad); }
    }
    OfcPuts(b, "\r\n");
}
static VOID PutText(OFC_BUF *b, PCSTR Body)
{
    /* CRLF line ends; a line starting with "." is doubled for SMTP later, not here */
    for (PCSTR p = Body; *p; p++) { if (*p == '\n') OfcPuts(b, "\r\n"); else if (*p != '\r') OfcPut(b, p, 1); }
    OfcPuts(b, "\r\n");
}
VOID BuildMessage(OFC_BUF *b, PCSTR From, PCSTR To, PCSTR Cc, PCSTR Subject, PCSTR Body, ATTACH *Att, ULONG AttCount, PCSTR InReplyTo)
{
    CHAR date[64], id[96], from[200];
    DateHeader(OfcToday(), OfcNowMinutes(), date, sizeof(date));
    AddressOnly(From, from, sizeof(from));
    PCSTR at = strchr(from, '@');
    _snprintf(id, sizeof(id), "<%08lX.%08lX@%s>", (ULONG)ShTicks(), (ULONG)OfcToday() * 1440 + (ULONG)OfcNowMinutes(), at ? at + 1 : "apexos");
    PutAddrs(b, "From", From);
    PutAddrs(b, "To", To);
    if (Cc && *Cc) PutAddrs(b, "Cc", Cc);
    PutHeader(b, "Subject", Subject);
    OfcPrintf(b, "Date: %s\r\nMessage-ID: %s\r\n", date, id);
    if (InReplyTo && *InReplyTo) OfcPrintf(b, "In-Reply-To: %s\r\n", InReplyTo);
    OfcPuts(b, "MIME-Version: 1.0\r\nX-Mailer: Apex Mail 2.0\r\n");
    if (!AttCount) { OfcPuts(b, "Content-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n"); PutText(b, Body); return; }
    CHAR bound[48];
    _snprintf(bound, sizeof(bound), "----=_ApexMail_%08lX", (ULONG)ShTicks());
    OfcPrintf(b, "Content-Type: multipart/mixed; boundary=\"%s\"\r\n\r\nThis is a multi-part message in MIME format.\r\n\r\n", bound);
    OfcPrintf(b, "--%s\r\nContent-Type: text/plain; charset=utf-8\r\nContent-Transfer-Encoding: 8bit\r\n\r\n", bound);
    PutText(b, Body);
    for (ULONG i = 0; i < AttCount; i++) {
        OfcPrintf(b, "--%s\r\nContent-Type: application/octet-stream; name=\"%s\"\r\nContent-Transfer-Encoding: base64\r\nContent-Disposition: attachment; filename=\"%s\"\r\n\r\n", bound, Att[i].Name, Att[i].Name);
        /* 76 characters a line */
        OFC_BUF e = { 0 };
        OfcBase64(&e, Att[i].Data, Att[i].Len);
        for (ULONG k = 0; k < e.Len; k += 76) { OfcPut(b, e.Data + k, MIN(76u, e.Len - k)); OfcPuts(b, "\r\n"); }
        OfcBufFree(&e);
    }
    OfcPrintf(b, "--%s--\r\n", bound);
}

/* ------------------------------------------------------------ calendar, contacts, tasks */
APPT *Appts[MAX_ITEMS]; ULONG ApptCount;
CONTACT *Contacts[MAX_ITEMS]; ULONG ContactCount;
TASK *Tasks[MAX_ITEMS]; ULONG TaskCount;
static VOID Path(PCWSTR Name, PWCHAR Out) { ShJoinPath(Out, 300, StoreRoot, Name); }
static VOID Copy(PCHAR Dst, ULONG Size, PCSTR Src) { _snprintf(Dst, Size, "%s", Src ? Src : ""); }
static LONG Num(PCSTR s) { LONG v = 0; BOOLEAN n = *s == '-'; if (n) s++; while (isdigit_(*s)) v = v * 10 + (*s++ - '0'); return n ? -v : v; }
VOID ItemsLoad(VOID)
{
    WCHAR p[300];
    OFC_LINES L;
    PCHAR line;
    Path(L"calendar.txt", p);
    if (StoreOk && OfcLinesOpen(&L, p)) {
        while ((line = OfcNextLine(&L)) != NULL && ApptCount < MAX_ITEMS) {
            PCHAR q = line;
            APPT *a = OfcAlloc(sizeof(APPT));
            if (!a) break;
            a->Day = Num(OfcField(&q)); a->Start = Num(OfcField(&q)); a->End = Num(OfcField(&q)); a->AllDay = Num(OfcField(&q)) != 0;
            Copy(a->Subject, sizeof(a->Subject), OfcField(&q)); Copy(a->Location, sizeof(a->Location), OfcField(&q));
            a->Notes = OfcStrDup(OfcField(&q));
            if (a->Day) Appts[ApptCount++] = a; else ExFreePool(a);
        }
        OfcLinesClose(&L);
    }
    Path(L"contacts.txt", p);
    if (StoreOk && OfcLinesOpen(&L, p)) {
        while ((line = OfcNextLine(&L)) != NULL && ContactCount < MAX_ITEMS) {
            PCHAR q = line;
            CONTACT *c = OfcAlloc(sizeof(CONTACT));
            if (!c) break;
            Copy(c->Name, sizeof(c->Name), OfcField(&q)); Copy(c->Company, sizeof(c->Company), OfcField(&q)); Copy(c->Title, sizeof(c->Title), OfcField(&q));
            Copy(c->Email, sizeof(c->Email), OfcField(&q)); Copy(c->Phone, sizeof(c->Phone), OfcField(&q)); Copy(c->Mobile, sizeof(c->Mobile), OfcField(&q));
            Copy(c->Address, sizeof(c->Address), OfcField(&q));
            c->Notes = OfcStrDup(OfcField(&q));
            if (c->Name[0] || c->Email[0]) Contacts[ContactCount++] = c; else ExFreePool(c);
        }
        OfcLinesClose(&L);
    }
    Path(L"tasks.txt", p);
    if (StoreOk && OfcLinesOpen(&L, p)) {
        while ((line = OfcNextLine(&L)) != NULL && TaskCount < MAX_ITEMS) {
            PCHAR q = line;
            TASK *t = OfcAlloc(sizeof(TASK));
            if (!t) break;
            t->Due = Num(OfcField(&q)); t->Priority = (UCHAR)Num(OfcField(&q)); t->Done = Num(OfcField(&q)) != 0;
            Copy(t->Subject, sizeof(t->Subject), OfcField(&q));
            t->Notes = OfcStrDup(OfcField(&q));
            if (t->Subject[0]) Tasks[TaskCount++] = t; else ExFreePool(t);
        }
        OfcLinesClose(&L);
    }
}
static VOID Esc(OFC_BUF *b, PCSTR s) { OfcPutEscaped(b, s ? s : "", s ? (ULONG)strlen(s) : 0); }
VOID ItemsSave(VOID)
{
    if (!StoreOk) return;
    WCHAR p[300];
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < ApptCount; i++) {
        APPT *a = Appts[i];
        OfcPrintf(&b, "%ld\t%ld\t%ld\t%u\t", a->Day, a->Start, a->End, a->AllDay);
        Esc(&b, a->Subject); OfcPuts(&b, "\t"); Esc(&b, a->Location); OfcPuts(&b, "\t"); Esc(&b, a->Notes); OfcPuts(&b, "\r\n");
    }
    Path(L"calendar.txt", p);
    IoWriteWholeFile(p, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
    for (ULONG i = 0; i < ContactCount; i++) {
        CONTACT *c = Contacts[i];
        PCSTR f[7] = { c->Name, c->Company, c->Title, c->Email, c->Phone, c->Mobile, c->Address };
        for (int k = 0; k < 7; k++) { Esc(&b, f[k]); OfcPuts(&b, "\t"); }
        Esc(&b, c->Notes); OfcPuts(&b, "\r\n");
    }
    Path(L"contacts.txt", p);
    IoWriteWholeFile(p, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
    for (ULONG i = 0; i < TaskCount; i++) {
        TASK *t = Tasks[i];
        OfcPrintf(&b, "%ld\t%u\t%u\t", t->Due, t->Priority, t->Done);
        Esc(&b, t->Subject); OfcPuts(&b, "\t"); Esc(&b, t->Notes); OfcPuts(&b, "\r\n");
    }
    Path(L"tasks.txt", p);
    IoWriteWholeFile(p, b.Data ? b.Data : "", b.Len);
    OfcBufFree(&b);
}
