/*
 * mail.c - Apex Mail, Apex Office's e-mail and organizer (like Outlook 2010): the main window.
 *
 * Four parts, picked at the bottom of the Navigation Pane: Mail (folders, the message list
 * grouped by date, and the Reading Pane), Calendar (day, week and month), Contacts (business
 * cards) and Tasks (a to-do list). Mail goes between the accounts on this computer by itself;
 * with an account set up (Send/Receive > Account Settings) it goes out by SMTP and comes in
 * by IMAP, both over TLS.
 */
#include "mail.h"

SHWINDOW MainWin;
#define Win MainWin
static const OFC_APP App = { "Apex Mail", RGB(36, 99, 166), RGB(22, 72, 128), OBS_INFO | OBS_HELP | OBS_EXIT, NULL, 0,
                             G_MAILAPP, "E-mail, calendar, contacts and tasks" };

#define NAV_W     206
#define LIST_W    340
#define NAVBTN_H  32
#define ITEM_H    44
#define GROUP_H   24

enum { V_MAIL, V_CALENDAR, V_CONTACTS, V_TASKS };
static int View;
static ULONG Folder;
static MSGHDR *Msgs;
static ULONG MsgCount;
static int Sel = -1;
static MSGBODY Body;
static OFC_TEXT Reading, Search, QuickTask;
static ULONG Unread[F_COUNT], WaitingN[F_COUNT];
static BOOLEAN ReadingPane = TRUE;
static int Arrange;                     /* 0 date, 1 from, 2 subject */
static LONG ListTop, CardTop, TaskTop;
static int Focus;                       /* 0 none, 1 search, 2 quick task */
static BOOLEAN CaretOn = TRUE;
static ULONGLONG CaretAt, LastPoll, LastAuto;
static CHAR Status[220];
static OFC_BAR Bar;
/* the message list as drawn: group headings and messages */
typedef struct { BOOLEAN Heading; ULONG Msg; CHAR Text[32]; } LROW;
static LROW *Rows;
static ULONG RowCount;
/* the calendar */
static int CalMode = 2;                 /* 0 day, 1 week, 2 month */
static LONG CalDay, CalScroll = 8 * 2 * 22;
static int SelAppt = -1, SelCard = -1, SelTask = -1;

enum {
    ID_NEWMAIL = OFC_FIRST, ID_NEWITEMS, ID_DELETE, ID_REPLY, ID_REPLYALL, ID_FORWARD, ID_MOVE, ID_UNREAD, ID_FLAG, ID_SENDRECV, ID_SENDALL,
    ID_UPDATE, ID_ACCOUNT, ID_READPANE, ID_BYDATE, ID_BYFROM, ID_BYSUBJECT, ID_NEWAPPT, ID_TODAY, ID_DAY, ID_WEEK, ID_MONTH, ID_NEWCONTACT,
    ID_EMAILCONTACT, ID_NEWTASK, ID_COMPLETE, ID_SEARCH, ID_EMPTYTRASH, ID_SAVEATT, ID_CTX_MAIL, ID_CTX_CAL, ID_CTX_CONTACTS, ID_CTX_TASKS,
};
enum { M_NEWITEMS = 2000, M_MOVE = 2100, M_ATTACH = 2200 };
enum {
    EL_FOLDER = 3000, EL_NAVBTN = 3010, EL_SEARCH = 3020, EL_ATTACH = 3030, EL_CALPREV = 3060, EL_CALNEXT, EL_CALTODAY, EL_MINIPREV, EL_MININEXT,
    EL_READING = 3070, EL_QUICKTASK = 3071, EL_ARRANGE = 3072,
    EL_MSG = 0x10000, EL_DAYCELL = 0x20000, EL_SLOT = 0x30000, EL_APPT = 0x40000, EL_MINIDAY = 0x50000, EL_CARD = 0x60000, EL_TASKROW = 0x70000, EL_TASKCHK = 0x78000,
};

static const OFC_ITEM MNewItems[] = {
    { ID_NEWMAIL, OB_BUTTON, G_MAIL, OF_LARGE, "New\nE-mail", 0, "New E-mail (Ctrl+N)\nWrite a message." },
    { ID_NEWITEMS, OB_MENU, G_NEW, OF_LARGE, "New\nItems", 0, "New Items\nAn appointment, a contact or a task." },
};
static const OFC_ITEM MDelItems[] = { { ID_DELETE, OB_BUTTON, G_DELETE, OF_LARGE, "Delete", 0, "Delete (Ctrl+D)\nMove the message to Deleted Items." } };
static const OFC_ITEM MRespItems[] = {
    { ID_REPLY, OB_BUTTON, G_REPLY, OF_LARGE, "Reply", 0, "Reply (Ctrl+R)\nAnswer the sender." },
    { ID_REPLYALL, OB_BUTTON, G_REPLYALL, OF_LARGE, "Reply\nAll", 0, "Reply All (Ctrl+Shift+R)\nAnswer the sender and everyone else on it." },
    { ID_FORWARD, OB_BUTTON, G_FORWARD, OF_LARGE, "Forward", 0, "Forward (Ctrl+F)\nSend the message on to someone else." },
};
static const OFC_ITEM MMoveItems[] = { { ID_MOVE, OB_MENU, G_FOLDER, OF_LARGE, "Move", 0, "Move\nPut the message in another folder." } };
static const OFC_ITEM MTagItems[] = {
    { ID_UNREAD, OB_BUTTON, G_MAIL, 0, "Unread/ Read", 0, "Unread/Read (Ctrl+U / Ctrl+Q)" },
    { ID_FLAG, OB_TOGGLE, G_FLAG, OF_ROW, "Follow Up", 0, "Follow Up\nFlag the message, to come back to." },
};
static const OFC_ITEM MFindItems[] = { { ID_SEARCH, OB_BUTTON, G_FIND, OF_LARGE, "Search", 0, "Search (Ctrl+E)\nFind messages in this folder." } };
static const OFC_GROUP MailHome[] = {
    OFC_GROUP_OF("New", MNewItems, 0), OFC_GROUP_OF("Delete", MDelItems, 0), OFC_GROUP_OF("Respond", MRespItems, 0), OFC_GROUP_OF("Move", MMoveItems, 0),
    OFC_GROUP_OF("Tags", MTagItems, 0), OFC_GROUP_OF("Find", MFindItems, 0),
};
static const OFC_ITEM CNewItems[] = {
    { ID_NEWAPPT, OB_BUTTON, G_CALENDAR, OF_LARGE, "New\nAppointment", 0, "New Appointment (Ctrl+N)" },
    { ID_NEWITEMS, OB_MENU, G_NEW, OF_LARGE, "New\nItems", 0, "New Items" },
};
static const OFC_ITEM CGoItems[] = { { ID_TODAY, OB_BUTTON, G_DATE, OF_LARGE, "Today", 0, "Today\nGo to today." } };
static const OFC_ITEM CArrItems[] = {
    { ID_DAY, OB_TOGGLE, G_PAGE, OF_LARGE, "Day", 0, "Day (Ctrl+Alt+1)" },
    { ID_WEEK, OB_TOGGLE, G_COLUMNS, OF_LARGE, "Week", 0, "Week (Ctrl+Alt+3)" },
    { ID_MONTH, OB_TOGGLE, G_CALENDAR, OF_LARGE, "Month", 0, "Month (Ctrl+Alt+4)" },
};
static const OFC_ITEM CDelItems[] = { { ID_DELETE, OB_BUTTON, G_DELETE, OF_LARGE, "Delete", 0, "Delete the appointment" } };
static const OFC_GROUP CalHome[] = { OFC_GROUP_OF("New", CNewItems, 0), OFC_GROUP_OF("Go To", CGoItems, 0), OFC_GROUP_OF("Arrange", CArrItems, 0), OFC_GROUP_OF("Actions", CDelItems, 0) };
static const OFC_ITEM PNewItems[] = {
    { ID_NEWCONTACT, OB_BUTTON, G_CONTACT, OF_LARGE, "New\nContact", 0, "New Contact (Ctrl+N)" },
    { ID_NEWITEMS, OB_MENU, G_NEW, OF_LARGE, "New\nItems", 0, "New Items" },
};
static const OFC_ITEM PCommItems[] = { { ID_EMAILCONTACT, OB_BUTTON, G_MAIL, OF_LARGE, "E-mail", 0, "E-mail\nWrite to this contact." } };
static const OFC_GROUP ContactsHome[] = { OFC_GROUP_OF("New", PNewItems, 0), OFC_GROUP_OF("Delete", MDelItems, 0), OFC_GROUP_OF("Communicate", PCommItems, 0), OFC_GROUP_OF("Find", MFindItems, 0) };
static const OFC_ITEM TNewItems[] = {
    { ID_NEWTASK, OB_BUTTON, G_TASK, OF_LARGE, "New\nTask", 0, "New Task (Ctrl+N)" },
    { ID_NEWITEMS, OB_MENU, G_NEW, OF_LARGE, "New\nItems", 0, "New Items" },
};
static const OFC_ITEM TManItems[] = { { ID_COMPLETE, OB_BUTTON, G_TODO, OF_LARGE, "Mark\nComplete", 0, "Mark Complete (Insert)\nThe task is done." } };
static const OFC_GROUP TasksHome[] = { OFC_GROUP_OF("New", TNewItems, 0), OFC_GROUP_OF("Delete", MDelItems, 0), OFC_GROUP_OF("Manage Task", TManItems, 0) };
static const OFC_ITEM SRItems[] = {
    { ID_SENDRECV, OB_BUTTON, G_SENDRECV, OF_LARGE, "Send/Receive\nAll Folders", 0, "Send/Receive All Folders (F9)\nSend what's in the Outbox and get new mail." },
    { ID_UPDATE, OB_BUTTON, G_REFRESH, 0, "Update Folder", 0, "Update Folder (Shift+F9)\nGet the new mail for the Inbox." },
    { ID_SENDALL, OB_BUTTON, G_SENDRECV, OF_ROW, "Send All", 0, "Send All\nSend everything in the Outbox." },
};
static const OFC_ITEM SRPrefItems[] = { { ID_ACCOUNT, OB_BUTTON, G_ACCOUNT, OF_LARGE, "Account\nSettings", 0, "Account Settings\nYour name and address, and your mail servers." } };
static const OFC_GROUP SRGroups[] = { OFC_GROUP_OF("Send & Receive", SRItems, 0), OFC_GROUP_OF("Preferences", SRPrefItems, 0) };
static const OFC_ITEM FolderItems[] = { { ID_EMPTYTRASH, OB_BUTTON, G_DELETE, OF_LARGE, "Empty\nFolder", 0, "Empty Deleted Items\nThrow away everything in Deleted Items for good." } };
static const OFC_GROUP FolderGroups[] = { OFC_GROUP_OF("Clean Up", FolderItems, 0) };
static const OFC_ITEM VLayItems[] = { { ID_READPANE, OB_CHECK, 0, 0, "Reading Pane", 0, "Reading Pane\nShow the message you pick beside the list." } };
static const OFC_ITEM VArrItems[] = {
    { ID_BYDATE, OB_TOGGLE, G_DATE, 0, "Date", 0, "Arrange by Date" },
    { ID_BYFROM, OB_TOGGLE, G_CONTACT, OF_ROW, "From", 0, "Arrange by From" },
    { ID_BYSUBJECT, OB_TOGGLE, G_TEXTBOX, OF_ROW, "Subject", 0, "Arrange by Subject" },
};
static const OFC_GROUP ViewGroups[] = { OFC_GROUP_OF("Layout", VLayItems, 0), OFC_GROUP_OF("Arrangement", VArrItems, 0) };
static const OFC_TAB Tabs[] = {
    { "Home", MailHome, ARRAYSIZE(MailHome), ID_CTX_MAIL, NULL, 0 },
    { "Home", CalHome, ARRAYSIZE(CalHome), ID_CTX_CAL, NULL, 0 },
    { "Home", ContactsHome, ARRAYSIZE(ContactsHome), ID_CTX_CONTACTS, NULL, 0 },
    { "Home", TasksHome, ARRAYSIZE(TasksHome), ID_CTX_TASKS, NULL, 0 },
    OFC_TAB_OF("Send / Receive", SRGroups), { "Folder", FolderGroups, ARRAYSIZE(FolderGroups), ID_CTX_MAIL, NULL, 0 },
    { "View", ViewGroups, ARRAYSIZE(ViewGroups), ID_CTX_MAIL, NULL, 0 },
};
static const OFC_ITEM Qat[] = {
    { ID_SENDRECV, OB_BUTTON, G_SENDRECV, 0, "Send/Receive", 0, "Send/Receive All Folders (F9)" },
    { ID_REPLY, OB_BUTTON, G_REPLY, 0, "Reply", 0, "Reply" },
};

/* ------------------------------------------------------------ text helpers */
/* the list and the Reading Pane use the document font: it has the accented letters names need */
static PAPXFONT LF(BOOLEAN Bold) { return OfcFont(DF_BODY, 10, Bold, FALSE); }
static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID TxtIn(PSURFACE s, PAPXFONT f, RECT r, PCSTR t, ULONG c, int Align)
{
    RECT clip = s->Clip, x;
    if (!IntersectRect(&x, &clip, &r)) return;
    GdiSetClip(s, &x);
    LONG w = FontMeasure(f, t), tx = Align == 2 ? r.right - 4 - w : Align == 1 ? r.left + (r.right - r.left - w) / 2 : r.left + 4;
    FontDraw(s, f, tx, r.top + (r.bottom - r.top - (f->Ascent + f->Descent)) / 2 + f->Ascent, t, c);
    GdiSetClip(s, &clip);
}
static VOID TimeText(LONG Min, PCHAR Out, ULONG Size) { _snprintf(Out, Size, "%ld:%02ld %s", (Min / 60 + 11) % 12 + 1, Min % 60, Min >= 720 ? "PM" : "AM"); }
static VOID WhenText(MSGHDR *m, PCHAR Out, ULONG Size)
{
    LONG today = OfcToday();
    if (!m->Day) { Out[0] = 0; return; }
    if (m->Day == today) TimeText(m->Minute, Out, Size);
    else if (today - m->Day < 7 && m->Day < today) { CHAR t[16]; TimeText(m->Minute, t, sizeof(t)); _snprintf(Out, Size, "%.3s %s", OfcDayNames[OfcWeekday(m->Day)], t); }
    else OfcDateText(m->Day, Out, Size);
}

/* ------------------------------------------------------------ loading */
static VOID LoadBody(VOID);
static int CmpRow(MSGHDR *a, MSGHDR *b)
{
    if (Arrange == 1) { CHAR x[160], y[160]; DisplayName(a->From, x, sizeof(x)); DisplayName(b->From, y, sizeof(y)); int k = OfcStrICmp(x, y); if (k) return k; }
    if (Arrange == 2) { PCSTR x = a->Subject, y = b->Subject; if (!_strnicmp(x, "re: ", 4)) x += 4; if (!_strnicmp(y, "re: ", 4)) y += 4; int k = OfcStrICmp(x, y); if (k) return k; }
    return (b->Day * 1440 + b->Minute) - (a->Day * 1440 + a->Minute) > 0 ? 1 : (b->Day * 1440 + b->Minute) == (a->Day * 1440 + a->Minute) ? 0 : -1;
}
static BOOLEAN Matches(MSGHDR *m)
{
    if (!Search.Len) return TRUE;
    CHAR q[128];
    ULONG n = MIN(Search.Len, 127u);
    memcpy(q, Search.Text, n);
    q[n] = 0;
    return OfcStrIStr(m->From, q) || OfcStrIStr(m->Subject, q) || OfcStrIStr(m->To, q);
}
static VOID BuildRows(VOID)
{
    if (Rows) ExFreePool(Rows);
    Rows = OfcAlloc((MsgCount * 2 + 8) * sizeof(LROW));
    RowCount = 0;
    if (!Rows) return;
    /* the arrangement */
    for (ULONG i = 1; i < MsgCount; i++) { MSGHDR t = Msgs[i]; ULONG k = i; while (k > 0 && CmpRow(&t, &Msgs[k - 1]) < 0) { Msgs[k] = Msgs[k - 1]; k--; } Msgs[k] = t; }
    LONG today = OfcToday(), wk = today - OfcWeekday(today);
    CHAR last[64] = "\x01";
    for (ULONG i = 0; i < MsgCount; i++) {
        MSGHDR *m = &Msgs[i];
        if (!Matches(m)) continue;
        CHAR g[64];
        if (Arrange == 1) DisplayName(m->From, g, sizeof(g));
        else if (Arrange == 2) _snprintf(g, sizeof(g), "%s", m->Subject[0] ? m->Subject : "(no subject)");
        else _snprintf(g, sizeof(g), "%s", m->Day == today ? "Today" : m->Day == today - 1 ? "Yesterday" : m->Day >= wk ? "Earlier This Week" : m->Day >= wk - 7 ? "Last Week" : m->Day >= wk - 14 ? "Two Weeks Ago" : "Older");
        if (strcmp(g, last)) { Rows[RowCount].Heading = TRUE; _snprintf(Rows[RowCount].Text, sizeof(Rows[0].Text), "%s", g); RowCount++; _snprintf(last, sizeof(last), "%s", g); }
        Rows[RowCount].Heading = FALSE; Rows[RowCount].Msg = i; RowCount++;
    }
}
static VOID Counts(VOID)
{
    for (ULONG f = 0; f < F_COUNT; f++) {
        MSGHDR *l;
        ULONG n = LoadFolder(f, &l), u = 0;
        for (ULONG i = 0; i < n; i++) if (!l[i].Read) u++;
        Unread[f] = u;
        WaitingN[f] = n;
        if (l) ExFreePool(l);
    }
}
static VOID Reload(BOOLEAN KeepSel)
{
    WCHAR keep[48] = L"";
    if (KeepSel && Sel >= 0 && (ULONG)Sel < MsgCount) wcscpy(keep, Msgs[Sel].File);
    if (Msgs) ExFreePool(Msgs);
    MsgCount = LoadFolder(Folder, &Msgs);
    Sel = -1;
    BuildRows();
    if (keep[0]) for (ULONG i = 0; i < MsgCount; i++) if (!_wcsicmp(Msgs[i].File, keep)) Sel = (int)i;
    Counts();
    LoadBody();
}
/* the title says where you are, as Outlook's does */
static VOID UpdateTitle(VOID)
{
    static CHAR title[200];
    CHAR me[200], addr[160];
    MyAddress(me, sizeof(me));
    AddressOnly(me, addr, sizeof(addr));
    static const PCSTR parts[4] = { NULL, "Calendar", "Contacts", "Tasks" };
    _snprintf(title, sizeof(title), "%s - %s - Apex Mail", View == V_MAIL ? FolderNames[Folder] : parts[View], addr);
    Win.Title = title;
    ShInvalidateWindow(&Win);
}
VOID MainChanged(VOID) { Reload(TRUE); UpdateTitle(); }
static VOID LoadBody(VOID)
{
    FreeBody(&Body);
    OfcTextSet(&Reading, "", 0);
    Reading.ScrollY = 0;
    if (Sel < 0 || (ULONG)Sel >= MsgCount) return;
    WCHAR dir[260], path[300];
    FolderPath(Folder, dir, ARRAYSIZE(dir));
    ShJoinPath(path, ARRAYSIZE(path), dir, Msgs[Sel].File);
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(path, &d, &n))) return;
    ParseBody(d, n, &Body);
    ExFreePool(d);
    if (Body.Text) OfcTextSet(&Reading, Body.Text, (ULONG)strlen(Body.Text));
}
static VOID Pick(int i)
{
    Sel = i;
    LoadBody();
    if (i >= 0 && !Msgs[i].Read) { Msgs[i].Read = TRUE; SaveFlags(Folder, Msgs, MsgCount); if (Unread[Folder]) Unread[Folder]--; }
}
static VOID GoFolder(ULONG f)
{
    Folder = f;
    View = V_MAIL;
    ListTop = 0;
    OfcTextSet(&Search, "", 0);
    Reload(FALSE);
    for (ULONG r = 0; r < RowCount; r++) if (!Rows[r].Heading) { Pick((int)Rows[r].Msg); break; }
    UpdateTitle();
}

/* ------------------------------------------------------------ geometry */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static RECT NavRect(VOID) { RECT c = Content(); return (RECT){ c.left, c.top, c.left + NAV_W, c.bottom }; }
static RECT NavBtn(int i) { RECT n = NavRect(); return MakeRect(n.left, n.bottom - (4 - i) * NAVBTN_H, NAV_W - 1, NAVBTN_H); }
static RECT Main(VOID) { RECT c = Content(); return (RECT){ c.left + NAV_W + 1, c.top, c.right, c.bottom }; }
static RECT ListRect(VOID) { RECT m = Main(); return (RECT){ m.left, m.top, ReadingPane ? MIN(m.left + LIST_W, m.right) : m.right, m.bottom }; }
static RECT SearchRect(VOID) { RECT l = ListRect(); return MakeRect(l.left + 6, l.top + 6, l.right - l.left - 12, 24); }
static RECT RowRect(ULONG r)
{
    RECT l = ListRect();
    LONG y = l.top + 62 - ListTop;
    for (ULONG i = 0; i < r; i++) y += Rows[i].Heading ? GROUP_H : ITEM_H;
    return MakeRect(l.left, y, l.right - l.left - 1, Rows[r].Heading ? GROUP_H : ITEM_H);
}
static RECT ReadRect(VOID) { RECT m = Main(), l = ListRect(); return (RECT){ l.right + 1, m.top, m.right, m.bottom }; }

/* ------------------------------------------------------------ painting: the Navigation Pane */
static VOID PaintNav(PSHWINDOW w, PSURFACE s)
{
    RECT n = NavRect();
    GdiGradientRect(s, n, RGB(233, 239, 247), RGB(219, 228, 240));
    GdiFillRect(s, MakeRect(n.right - 1, n.top, 1, n.bottom - n.top), RGB(150, 166, 190));
    static const PCSTR titles[4] = { "Mail", "Calendar", "Contacts", "Tasks" };
    RECT hdr = MakeRect(n.left, n.top, NAV_W - 1, 26);
    GdiGradientRect(s, hdr, RGB(221, 232, 245), RGB(196, 214, 236));
    TxtIn(s, Apxw.FontUiBold, hdr, titles[View], RGB(21, 66, 139), 0);
    LONG y = n.top + 32;
    if (View == V_MAIL) {
        CHAR who[200];
        _snprintf(who, sizeof(who), "%s", Acct.Email[0] ? Acct.Email : "Personal Folders");
        Txt(s, Apxw.FontUiBold, n.left + 10, y, who, RGB(30, 40, 60));
        y += 22;
        static const int order[F_COUNT] = { F_INBOX, F_DRAFTS, F_SENT, F_DELETED, F_JUNK, F_OUTBOX };
        for (int k = 0; k < F_COUNT; k++) {
            ULONG f = (ULONG)order[k];
            RECT r = MakeRect(n.left + 4, y, NAV_W - 9, 22);
            if (f == Folder) GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
            else if (w->Hot == EL_FOLDER + (int)f) GdiRoundRect(s, r, 2, RGB(255, 245, 204), RGB(255, 232, 166));
            OfcGlyph(s, MakeRect(r.left + 12, r.top, 18, 22), f == F_INBOX ? G_INBOX : f == F_DELETED ? G_DELETE : f == F_SENT ? G_FORWARD : G_FOLDER, RGB(70, 90, 120));
            CHAR t[64];
            BOOLEAN bold = (f == F_INBOX || f == F_JUNK) ? Unread[f] > 0 : (f == F_DRAFTS || f == F_OUTBOX) && WaitingN[f];
            if ((f == F_INBOX || f == F_JUNK) && Unread[f]) _snprintf(t, sizeof(t), "%s (%lu)", FolderNames[f], Unread[f]);
            else if ((f == F_DRAFTS || f == F_OUTBOX) && WaitingN[f]) _snprintf(t, sizeof(t), "%s [%lu]", FolderNames[f], WaitingN[f]);
            else _snprintf(t, sizeof(t), "%s", FolderNames[f]);
            TxtIn(s, bold ? Apxw.FontUiBold : Apxw.FontUi, (RECT){ r.left + 34, r.top, r.right, r.bottom }, t, bold && f == F_INBOX ? RGB(21, 66, 139) : RGB(20, 20, 20), 0);
            y += 23;
        }
    } else if (View == V_CALENDAR) {
        /* the Date Navigator: a small month */
        LONG yy, mm, dd;
        OfcDateParts(CalDay, &yy, &mm, &dd);
        RECT mh = MakeRect(n.left + 8, y, NAV_W - 17, 20);
        CHAR t[40];
        _snprintf(t, sizeof(t), "%s %ld", OfcMonthNames[mm - 1], yy);
        TxtIn(s, Apxw.FontUiBold, mh, t, RGB(30, 40, 60), 1);
        for (int q = 0; q < 4; q++) { GdiFillRect(s, MakeRect(mh.left + 6 + q, mh.top + 10 - q, 1, q * 2 + 1), RGB(60, 80, 110)); GdiFillRect(s, MakeRect(mh.right - 7 - q, mh.top + 10 - q, 1, q * 2 + 1), RGB(60, 80, 110)); }
        y += 22;
        LONG cw = (NAV_W - 17) / 7;
        for (int d = 0; d < 7; d++) { CHAR dn[3] = { OfcDayNames[d][0], OfcDayNames[d][1], 0 }; TxtIn(s, Apxw.FontSmall, MakeRect(n.left + 8 + d * cw, y, cw, 16), dn, RGB(90, 96, 108), 1); }
        y += 17;
        GdiFillRect(s, MakeRect(n.left + 8, y - 1, cw * 7, 1), RGB(170, 180, 196));
        LONG first = OfcDateMake(yy, mm, 1), start = first - OfcWeekday(first), today = OfcToday();
        for (int k = 0; k < 42; k++) {
            LONG day = start + k, py, pm, pd;
            OfcDateParts(day, &py, &pm, &pd);
            RECT r = MakeRect(n.left + 8 + (k % 7) * cw, y + (k / 7) * 17, cw, 17);
            if (day == CalDay) GdiFillRect(s, r, RGB(255, 226, 150));
            if (day == today) GdiRoundFrame(s, r, 0, RGB(216, 120, 40));
            CHAR dn[4];
            _snprintf(dn, sizeof(dn), "%ld", pd);
            BOOLEAN busy = FALSE;
            for (ULONG a = 0; a < ApptCount && !busy; a++) if (Appts[a]->Day == day) busy = TRUE;
            TxtIn(s, busy ? Apxw.FontUiBold : Apxw.FontSmall, r, dn, pm == mm ? RGB(20, 20, 20) : RGB(150, 156, 166), 1);
        }
        y += 6 * 17 + 14;
        Txt(s, Apxw.FontUiBold, n.left + 10, y, "My Calendars", RGB(30, 40, 60));
        y += 22;
        RECT cb = MakeRect(n.left + 20, y + 3, 13, 13);
        GdiFillRect(s, cb, RGB(255, 255, 255)); GdiRoundFrame(s, cb, 0, RGB(110, 120, 140));
        for (int q = 0; q < 7; q++) GdiFillRect(s, MakeRect(cb.left + 2 + q, cb.top + (q < 3 ? 5 + q : 10 - q), 2, 2), RGB(30, 60, 120));
        Txt(s, Apxw.FontUi, n.left + 40, y + 1, "Calendar", RGB(20, 20, 20));
    } else {
        Txt(s, Apxw.FontUiBold, n.left + 10, y, View == V_CONTACTS ? "My Contacts" : "My Tasks", RGB(30, 40, 60));
        y += 22;
        RECT r = MakeRect(n.left + 4, y, NAV_W - 9, 22);
        GdiRoundRect(s, r, 2, RGB(255, 226, 150), RGB(252, 200, 110));
        OfcGlyph(s, MakeRect(r.left + 12, r.top, 18, 22), View == V_CONTACTS ? G_CONTACT : G_TASK, RGB(70, 90, 120));
        TxtIn(s, Apxw.FontUi, (RECT){ r.left + 34, r.top, r.right, r.bottom }, View == V_CONTACTS ? "Contacts" : "To-Do List", RGB(20, 20, 20), 0);
    }
    /* the buttons: Mail, Calendar, Contacts, Tasks */
    static const UCHAR glyphs[4] = { G_MAIL, G_CALENDAR, G_CONTACT, G_TASK };
    for (int i = 0; i < 4; i++) {
        RECT r = NavBtn(i);
        BOOLEAN cur = i == View, hot = w->Hot == EL_NAVBTN + i;
        GdiGradientRect(s, r, cur ? RGB(255, 226, 150) : hot ? RGB(255, 245, 210) : RGB(234, 240, 248), cur ? RGB(252, 196, 100) : hot ? RGB(255, 222, 150) : RGB(209, 221, 237));
        GdiFillRect(s, MakeRect(r.left, r.top, r.right - r.left, 1), RGB(150, 166, 190));
        OfcGlyph(s, MakeRect(r.left + 10, r.top, 20, r.bottom - r.top), glyphs[i], RGB(40, 60, 100));
        TxtIn(s, Apxw.FontUiBold, (RECT){ r.left + 36, r.top, r.right, r.bottom }, titles[i], RGB(21, 40, 80), 0);
    }
}

/* ------------------------------------------------------------ painting: Mail */
static VOID PaintSearchBox(PSURFACE s, RECT sr, PCSTR Hint)
{
    GdiFillRect(s, sr, RGB(255, 255, 255));
    GdiRoundFrame(s, sr, 0, Focus == 1 ? RGB(229, 195, 101) : RGB(171, 182, 200));
    RECT tr = { sr.left + 5, sr.top + 2, sr.right - 22, sr.bottom - 1 };
    Search.Font = Apxw.FontUi; Search.Color = RGB(0, 0, 0);
    if (Search.Len || Focus == 1) OfcTextPaint(&Search, s, tr, Focus == 1, CaretOn);
    else TxtIn(s, Apxw.FontUi, sr, Hint, RGB(140, 146, 156), 0);
    OfcGlyph(s, MakeRect(sr.right - 20, sr.top, 18, sr.bottom - sr.top), G_FIND, RGB(90, 100, 120));
}
static VOID PaintList(PSHWINDOW w, PSURFACE s)
{
    RECT l = ListRect(), clip = s->Clip, x;
    GdiFillRect(s, l, RGB(255, 255, 255));
    GdiFillRect(s, MakeRect(l.right - 1, l.top, 1, l.bottom - l.top), RGB(170, 182, 200));
    CHAR hint[64];
    _snprintf(hint, sizeof(hint), "Search %s (Ctrl+E)", FolderNames[Folder]);
    PaintSearchBox(s, SearchRect(), hint);
    RECT ar = MakeRect(l.left, l.top + 36, l.right - l.left - 1, 24);
    GdiGradientRect(s, ar, RGB(246, 248, 251), RGB(228, 234, 242));
    static const PCSTR arr[3] = { "Arrange By: Date", "Arrange By: From", "Arrange By: Subject" };
    TxtIn(s, Apxw.FontUiBold, (RECT){ ar.left + 6, ar.top, ar.right, ar.bottom }, arr[Arrange], w->Hot == EL_ARRANGE ? RGB(21, 66, 139) : RGB(40, 50, 70), 0);
    TxtIn(s, Apxw.FontSmall, ar, Arrange ? "A on top" : "Newest on top", RGB(90, 100, 120), 2);
    RECT body = { l.left, l.top + 61, l.right - 1, l.bottom };
    IntersectRect(&x, &clip, &body);
    GdiSetClip(s, &x);
    if (!RowCount) TxtIn(s, Apxw.FontUi, MakeRect(l.left, body.top + 20, l.right - l.left, 24), Search.Len ? "No items match your search." : "There are no items to show in this view.", RGB(110, 116, 126), 1);
    LONG y = body.top + 1 - ListTop;
    for (ULONG r = 0; r < RowCount && y < l.bottom; r++) {
        LONG h = Rows[r].Heading ? GROUP_H : ITEM_H;
        if (y + h < body.top) { y += h; continue; }
        RECT rr = MakeRect(l.left, y, l.right - l.left - 1, h);
        if (Rows[r].Heading) {
            for (int q = 0; q < 4; q++) GdiFillRect(s, MakeRect(rr.left + 8 + q, rr.top + 9 + q, 7 - 2 * q, 1), RGB(80, 100, 130));
            TxtIn(s, Apxw.FontUiBold, (RECT){ rr.left + 20, rr.top, rr.right, rr.bottom }, Rows[r].Text, RGB(30, 57, 91), 0);
            GdiFillRect(s, MakeRect(rr.left + 6, rr.bottom - 2, rr.right - rr.left - 12, 1), RGB(170, 190, 220));
        } else {
            MSGHDR *m = &Msgs[Rows[r].Msg];
            BOOLEAN cur = (int)Rows[r].Msg == Sel;
            if (cur) GdiFillRect(s, rr, ShIsActive(w) ? RGB(197, 222, 250) : RGB(223, 228, 235));
            else if (w->Hot == EL_MSG + (int)r) GdiFillRect(s, rr, RGB(232, 242, 254));
            if (!m->Read) GdiFillRect(s, MakeRect(rr.left, rr.top + 2, 3, h - 4), RGB(43, 110, 200));
            CHAR who[160], when[40];
            if (Folder == F_SENT || Folder == F_DRAFTS || Folder == F_OUTBOX) { CHAR first[160]; DisplayName(m->To, first, sizeof(first)); _snprintf(who, sizeof(who), "%s", first[0] ? first : "(no recipient)"); }
            else DisplayName(m->From, who, sizeof(who));
            WhenText(m, when, sizeof(when));
            LONG ww = FontMeasure(Apxw.FontSmall, when);
            RECT l1 = { rr.left + 26, rr.top + 3, rr.right - ww - 30, rr.top + 21 };
            OfcGlyph(s, MakeRect(rr.left + 6, rr.top + 4, 18, 18), G_MAIL, m->Read ? RGB(150, 160, 175) : RGB(200, 160, 40));
            TxtIn(s, LF(!m->Read), l1, who, RGB(20, 20, 20), 0);
            TxtIn(s, Apxw.FontSmall, (RECT){ rr.right - ww - 30, rr.top + 3, rr.right - 24, rr.top + 21 }, when, RGB(90, 96, 108), 2);
            RECT l2 = { rr.left + 26, rr.top + 21, rr.right - 26, rr.top + 40 };
            TxtIn(s, LF(FALSE), l2, m->Subject[0] ? m->Subject : "(no subject)", m->Read ? RGB(70, 76, 86) : RGB(21, 66, 139), 0);
            if (m->Flag) OfcGlyph(s, MakeRect(rr.right - 22, rr.top + 20, 18, 20), G_FLAG, RGB(220, 50, 40));
            else GdiFillRect(s, MakeRect(rr.right - 15, rr.top + 26, 5, 8), RGB(225, 228, 233));
            if (m->Attach) OfcGlyph(s, MakeRect(rr.right - 22, rr.top + 2, 18, 18), G_ATTACH, RGB(90, 96, 108));
            GdiFillRect(s, MakeRect(rr.left + 6, rr.bottom - 1, rr.right - rr.left - 12, 1), RGB(226, 230, 236));
        }
        y += h;
    }
    GdiSetClip(s, &clip);
}
static RECT AttachRect(ULONG i, RECT r)
{
    LONG x = r.left + 16;
    for (ULONG k = 0; k < i; k++) x += MIN(220, FontMeasure(Apxw.FontUi, Body.Att[k].Name) + 70) + 6;
    return MakeRect(x, r.top + 112, MIN(220, FontMeasure(Apxw.FontUi, Body.Att[i].Name) + 70), 24);
}
static LONG ReadingTop(RECT r) { return r.top + (Body.AttCount ? 146 : 116); }
static VOID PaintReading(PSHWINDOW w, PSURFACE s)
{
    RECT r = ReadRect(), clip = s->Clip, x;
    if (r.right <= r.left) return;
    GdiFillRect(s, r, RGB(255, 255, 255));
    if (Sel < 0 || (ULONG)Sel >= MsgCount) { TxtIn(s, Apxw.FontUi, MakeRect(r.left, r.top + 40, r.right - r.left, 24), "Click a message to read it here.", RGB(120, 126, 136), 1); return; }
    IntersectRect(&x, &clip, &r);
    GdiSetClip(s, &x);
    MSGHDR *m = &Msgs[Sel];
    GdiGradientRect(s, MakeRect(r.left, r.top, r.right - r.left, ReadingTop(r) - r.top - 6), RGB(250, 251, 253), RGB(236, 241, 248));
    Txt(s, OfcFont(DF_BODY, 14, TRUE, FALSE), r.left + 16, r.top + 10, m->Subject[0] ? m->Subject : "(no subject)", RGB(20, 20, 20));
    CHAR t[400], when[64], tm[16];
    Txt(s, LF(TRUE), r.left + 16, r.top + 40, m->From, RGB(30, 40, 60));
    OfcDateLong(m->Day, when, sizeof(when));
    TimeText(m->Minute, tm, sizeof(tm));
    _snprintf(t, sizeof(t), "Sent:  %s %s", when, tm);
    Txt(s, Apxw.FontSmall, r.left + 16, r.top + 62, t, RGB(90, 96, 108));
    _snprintf(t, sizeof(t), "To:  %s", m->To);
    Txt(s, OfcFont(DF_BODY, 9, FALSE, FALSE), r.left + 16, r.top + 78, t, RGB(90, 96, 108));
    if (m->Cc[0]) { _snprintf(t, sizeof(t), "Cc:  %s", m->Cc); Txt(s, OfcFont(DF_BODY, 9, FALSE, FALSE), r.left + 16, r.top + 94, t, RGB(90, 96, 108)); }
    for (ULONG i = 0; i < Body.AttCount; i++) {
        RECT a = AttachRect(i, r);
        GdiRoundRect(s, a, 3, w->Hot == EL_ATTACH + (int)i ? RGB(255, 240, 200) : RGB(255, 255, 255), w->Hot == EL_ATTACH + (int)i ? RGB(255, 222, 150) : RGB(240, 243, 248));
        GdiRoundFrame(s, a, 3, RGB(170, 182, 200));
        OfcGlyph(s, MakeRect(a.left + 4, a.top, 18, a.bottom - a.top), G_ATTACH, RGB(80, 90, 110));
        CHAR an[200];
        _snprintf(an, sizeof(an), "%s (%lu KB)", Body.Att[i].Name, (Body.Att[i].Len + 1023) / 1024);
        TxtIn(s, Apxw.FontUi, (RECT){ a.left + 22, a.top, a.right - 4, a.bottom }, an, RGB(20, 20, 20), 0);
    }
    LONG top = ReadingTop(r);
    GdiFillRect(s, MakeRect(r.left + 10, top - 6, r.right - r.left - 20, 1), RGB(200, 208, 220));
    Reading.Font = OfcFont(DF_BODY, 11, FALSE, FALSE);
    Reading.Color = RGB(0, 0, 0);
    Reading.ReadOnly = TRUE;
    OfcTextPaint(&Reading, s, (RECT){ r.left + 16, top, r.right - 14, r.bottom - 6 }, FALSE, FALSE);
    GdiSetClip(s, &clip);
}

/* ------------------------------------------------------------ painting: Calendar */
static ULONG ApptColor(ULONG i) { static const ULONG c[] = { RGB(160, 195, 255), RGB(255, 196, 150), RGB(190, 226, 160), RGB(236, 180, 220) }; return c[i % 4]; }
static RECT CalBody(VOID) { RECT m = Main(); return (RECT){ m.left, m.top + 38, m.right, m.bottom }; }
static RECT MonthCell(int k) { RECT b = CalBody(); LONG cw = (b.right - b.left) / 7, ch = (b.bottom - b.top - 22) / 6; return MakeRect(b.left + (k % 7) * cw, b.top + 22 + (k / 7) * ch, cw, ch); }
static LONG MonthStart(VOID) { LONG y, m, d; OfcDateParts(CalDay, &y, &m, &d); LONG f = OfcDateMake(y, m, 1); return f - OfcWeekday(f); }
static LONG WeekStart(VOID) { return CalMode == 1 ? CalDay - OfcWeekday(CalDay) : CalDay; }
static int Columns(VOID) { return CalMode == 1 ? 7 : 1; }
#define SLOT_H 22
#define RULER_W 56
static RECT SlotArea(VOID) { RECT b = CalBody(); return (RECT){ b.left + RULER_W, b.top + 48, b.right - 2, b.bottom }; }
static RECT ApptRect(APPT *a)
{
    RECT sa = SlotArea();
    int col = (int)(a->Day - WeekStart());
    LONG cw = (sa.right - sa.left) / Columns();
    if (a->AllDay) return MakeRect(sa.left + col * cw + 2, sa.top - 22, cw - 4, 19);
    LONG y0 = sa.top + a->Start * SLOT_H / 30 - CalScroll, y1 = sa.top + MAX(a->End, a->Start + 30) * SLOT_H / 30 - CalScroll;
    return MakeRect(sa.left + col * cw + 3, y0 + 1, cw - 10, y1 - y0 - 2);
}
static VOID PaintCalendar(PSHWINDOW w, PSURFACE s)
{
    RECT m = Main(), clip = s->Clip, x;
    GdiFillRect(s, m, RGB(255, 255, 255));
    /* the header: arrows, the dates shown, and the view */
    RECT h = MakeRect(m.left, m.top, m.right - m.left, 38);
    GdiGradientRect(s, h, RGB(232, 239, 249), RGB(206, 221, 241));
    for (int i = 0; i < 2; i++) {
        RECT ar = MakeRect(h.left + 10 + i * 28, h.top + 7, 24, 24);
        if (w->Hot == EL_CALPREV + i) GdiRoundRect(s, ar, 3, RGB(255, 240, 200), RGB(255, 218, 140));
        for (int q = 0; q < 6; q++) GdiFillRect(s, MakeRect(i ? ar.left + 9 + q : ar.left + 14 - q, ar.top + 6 + q, 1, 12 - 2 * q), RGB(40, 60, 100));
    }
    LONG yy, mm, dd;
    OfcDateParts(CalDay, &yy, &mm, &dd);
    CHAR t[80];
    if (CalMode == 2) _snprintf(t, sizeof(t), "%s %ld", OfcMonthNames[mm - 1], yy);
    else if (CalMode == 1) { LONG a = WeekStart(), y2, m2, d2, y1, m1, d1; OfcDateParts(a, &y1, &m1, &d1); OfcDateParts(a + 6, &y2, &m2, &d2); _snprintf(t, sizeof(t), "%s %ld - %s %ld, %ld", OfcMonthNames[m1 - 1], d1, OfcMonthNames[m2 - 1], d2, y2); }
    else OfcDateLong(CalDay, t, sizeof(t));
    Txt(s, OfcFont(DF_BODY, 16, FALSE, FALSE), h.left + 72, h.top + 6, t, RGB(21, 40, 80));
    RECT body = CalBody();
    IntersectRect(&x, &clip, &body);
    GdiSetClip(s, &x);
    LONG today = OfcToday();
    if (CalMode == 2) {
        LONG cw = (body.right - body.left) / 7;
        for (int d = 0; d < 7; d++) TxtIn(s, Apxw.FontUi, MakeRect(body.left + d * cw, body.top, cw, 22), OfcDayNames[d], RGB(60, 70, 90), 1);
        LONG start = MonthStart();
        for (int k = 0; k < 42; k++) {
            RECT c = MonthCell(k);
            LONG day = start + k, py, pm, pd;
            OfcDateParts(day, &py, &pm, &pd);
            if (pm != mm) GdiFillRect(s, c, RGB(244, 246, 249));
            if (day == CalDay) GdiFillRect(s, c, RGB(233, 242, 254));
            GdiRoundFrame(s, InflateRectR(c, 0), 0, RGB(200, 210, 225));
            RECT dh = MakeRect(c.left + 1, c.top + 1, c.right - c.left - 2, 18);
            if (day == today) GdiFillRect(s, dh, RGB(250, 205, 120));
            CHAR dn[24];
            if (pd == 1) _snprintf(dn, sizeof(dn), "%.3s %ld", OfcMonthNames[pm - 1], pd); else _snprintf(dn, sizeof(dn), "%ld", pd);
            TxtIn(s, day == today ? Apxw.FontUiBold : Apxw.FontSmall, dh, dn, pm == mm ? RGB(30, 40, 60) : RGB(140, 146, 156), 0);
            LONG ay = c.top + 20, shown = 0;
            for (ULONG a = 0; a < ApptCount; a++) {
                if (Appts[a]->Day != day) continue;
                if (ay + 17 > c.bottom - 2) { shown++; continue; }
                RECT ar = MakeRect(c.left + 3, ay, c.right - c.left - 6, 16);
                GdiRoundRect(s, ar, 2, ApptColor(a), ApptColor(a));
                if ((int)a == SelAppt) GdiRoundFrame(s, ar, 2, RGB(30, 60, 120));
                CHAR at[160], tm[16];
                if (Appts[a]->AllDay) _snprintf(at, sizeof(at), "%s", Appts[a]->Subject);
                else { TimeText(Appts[a]->Start, tm, sizeof(tm)); _snprintf(at, sizeof(at), "%s %s", tm, Appts[a]->Subject); }
                TxtIn(s, Apxw.FontSmall, ar, at, RGB(20, 20, 20), 0);
                ay += 18;
            }
            if (shown) { CHAR more[16]; _snprintf(more, sizeof(more), "+%ld more", shown); TxtIn(s, Apxw.FontSmall, MakeRect(c.left, c.bottom - 15, c.right - c.left - 4, 14), more, RGB(21, 66, 139), 2); }
        }
    } else {
        RECT sa = SlotArea();
        int cols = Columns();
        LONG cw = (sa.right - sa.left) / cols;
        /* the day headings and the all-day strip */
        for (int c = 0; c < cols; c++) {
            LONG day = WeekStart() + c, py, pm, pd;
            OfcDateParts(day, &py, &pm, &pd);
            RECT dh = MakeRect(sa.left + c * cw, body.top, cw, 24);
            GdiGradientRect(s, dh, day == today ? RGB(255, 226, 150) : RGB(240, 244, 250), day == today ? RGB(252, 200, 110) : RGB(222, 230, 242));
            GdiRoundFrame(s, dh, 0, RGB(190, 200, 216));
            CHAR dn[40];
            if (cols == 1) _snprintf(dn, sizeof(dn), "%s", OfcDayNames[OfcWeekday(day)]);
            else _snprintf(dn, sizeof(dn), "%ld %s", pd, OfcDayNames[OfcWeekday(day)]);
            TxtIn(s, Apxw.FontUiBold, dh, dn, RGB(30, 40, 60), 1);
            GdiFillRect(s, MakeRect(dh.left, sa.top - 24, cw, 24), RGB(232, 238, 248));
        }
        /* the slots */
        RECT slots = { body.left, sa.top, body.right, body.bottom }, sx;
        IntersectRect(&sx, &x, &slots);
        GdiSetClip(s, &sx);
        for (int k = 0; k < 48; k++) {
            LONG y = sa.top + k * SLOT_H - CalScroll;
            if (y + SLOT_H < sa.top || y > body.bottom) continue;
            BOOLEAN work = k >= 16 && k < 34;
            GdiFillRect(s, MakeRect(sa.left, y, sa.right - sa.left, SLOT_H), work ? RGB(255, 255, 255) : RGB(234, 240, 249));
            GdiFillRect(s, MakeRect(sa.left, y, sa.right - sa.left, 1), k % 2 ? RGB(232, 236, 242) : RGB(200, 210, 225));
            if (!(k % 2)) {
                CHAR hr[8];
                _snprintf(hr, sizeof(hr), "%d", (k / 2 + 11) % 12 + 1);
                Txt(s, OfcFont(DF_BODY, 14, FALSE, FALSE), body.left + 8, y + 1, hr, RGB(80, 90, 110));
                Txt(s, Apxw.FontSmall, body.left + 32, y + 3, k < 24 ? "am" : "pm", RGB(110, 116, 126));
            }
        }
        for (int c = 0; c <= cols; c++) GdiFillRect(s, MakeRect(sa.left + c * cw, sa.top, 1, body.bottom - sa.top), RGB(190, 200, 216));
        GdiSetClip(s, &x);
        for (ULONG a = 0; a < ApptCount; a++) {
            APPT *ap = Appts[a];
            if (ap->Day < WeekStart() || ap->Day >= WeekStart() + cols) continue;
            RECT ar = ApptRect(ap);
            if (!ap->AllDay) { RECT ac; IntersectRect(&ac, &sx, &ar); if (RectEmpty(&ac)) continue; GdiSetClip(s, &sx); }
            GdiRoundRect(s, ar, 3, ApptColor(a), ApptColor(a));
            GdiFillRect(s, MakeRect(ar.left, ar.top, 5, ar.bottom - ar.top), RGB(60, 100, 180));
            GdiRoundFrame(s, ar, 3, (int)a == SelAppt ? RGB(20, 40, 100) : RGB(110, 140, 190));
            CHAR at[220];
            _snprintf(at, sizeof(at), "%s%s%s", ap->Subject, ap->Location[0] ? "; " : "", ap->Location);
            TxtIn(s, Apxw.FontUi, MakeRect(ar.left + 6, ar.top, ar.right - ar.left - 8, MIN(20, ar.bottom - ar.top)), at, RGB(10, 20, 40), 0);
            GdiSetClip(s, &x);
        }
        /* a line at the time it is now */
        LONG nowy = sa.top + OfcNowMinutes() * SLOT_H / 30 - CalScroll;
        if (today >= WeekStart() && today < WeekStart() + cols && nowy > sa.top) { GdiSetClip(s, &sx); GdiFillRect(s, MakeRect(sa.left + (today - WeekStart()) * cw, nowy, cw, 2), RGB(240, 150, 40)); }
    }
    GdiSetClip(s, &clip);
}

/* ------------------------------------------------------------ painting: Contacts and Tasks */
#define CARD_W 226
#define CARD_H 136
static RECT CardRect(ULONG i)
{
    RECT m = Main();
    LONG per = MAX(1, (m.right - m.left - 16) / (CARD_W + 12));
    return MakeRect(m.left + 14 + (LONG)(i % per) * (CARD_W + 12), m.top + 44 + (LONG)(i / per) * (CARD_H + 12) - CardTop, CARD_W, CARD_H);
}
static BOOLEAN ContactMatches(CONTACT *c)
{
    if (!Search.Len) return TRUE;
    CHAR q[128];
    ULONG n = MIN(Search.Len, 127u);
    memcpy(q, Search.Text, n); q[n] = 0;
    return OfcStrIStr(c->Name, q) || OfcStrIStr(c->Company, q) || OfcStrIStr(c->Email, q) || OfcStrIStr(c->Phone, q);
}
static ULONG Shown[MAX_ITEMS], ShownCount;
static VOID PaintContacts(PSHWINDOW w, PSURFACE s)
{
    RECT m = Main(), clip = s->Clip, x;
    GdiFillRect(s, m, RGB(255, 255, 255));
    PaintSearchBox(s, MakeRect(m.left + 14, m.top + 8, 300, 24), "Search Contacts (Ctrl+E)");
    RECT body = { m.left, m.top + 40, m.right, m.bottom };
    IntersectRect(&x, &clip, &body);
    GdiSetClip(s, &x);
    ShownCount = 0;
    for (ULONG i = 0; i < ContactCount; i++) if (ContactMatches(Contacts[i])) Shown[ShownCount++] = i;
    if (!ShownCount) TxtIn(s, Apxw.FontUi, MakeRect(m.left, body.top + 20, m.right - m.left, 24), ContactCount ? "No contacts match your search." : "No contacts yet. Click New Contact to add one.", RGB(110, 116, 126), 1);
    for (ULONG k = 0; k < ShownCount; k++) {
        CONTACT *c = Contacts[Shown[k]];
        RECT r = CardRect(k);
        if (r.top > m.bottom) break;
        BOOLEAN sel = (int)Shown[k] == SelCard;
        GdiFillRect(s, MakeRect(r.left + 3, r.top + 3, CARD_W, CARD_H), ARGB(40, 0, 0, 0));
        GdiFillRect(s, r, RGB(255, 255, 255));
        RECT hb = MakeRect(r.left, r.top, CARD_W, 26);
        GdiGradientRect(s, hb, sel ? RGB(255, 226, 150) : RGB(219, 229, 241), sel ? RGB(252, 200, 110) : RGB(194, 211, 233));
        TxtIn(s, Apxw.FontUiBold, hb, c->Name[0] ? c->Name : c->Email, RGB(21, 40, 80), 0);
        GdiRoundFrame(s, r, 0, sel ? RGB(229, 165, 60) : w->Hot == EL_CARD + (int)k ? RGB(229, 195, 101) : RGB(170, 182, 200));
        PCSTR lines[6] = { c->Company, c->Title, c->Phone[0] ? c->Phone : c->Mobile, c->Email, c->Address, NULL };
        LONG y = r.top + 32;
        for (int i = 0; i < 5; i++) {
            if (!lines[i] || !lines[i][0]) continue;
            TxtIn(s, i == 3 ? Apxw.FontUi : Apxw.FontSmall, MakeRect(r.left + 4, y, CARD_W - 8, 18), lines[i], i == 3 ? RGB(21, 66, 139) : RGB(50, 56, 66), 0);
            y += 19;
            if (y > r.bottom - 18) break;
        }
    }
    GdiSetClip(s, &clip);
}
static RECT TaskRow(ULONG k) { RECT m = Main(); return MakeRect(m.left, m.top + 60 + (LONG)k * 26 - TaskTop, m.right - m.left, 26); }
static VOID PaintTasks(PSHWINDOW w, PSURFACE s)
{
    RECT m = Main(), clip = s->Clip, x;
    GdiFillRect(s, m, RGB(255, 255, 255));
    RECT hr = MakeRect(m.left, m.top, m.right - m.left, 24);
    GdiGradientRect(s, hr, RGB(246, 248, 251), RGB(225, 231, 240));
    LONG dueX = m.right - 260, priX = m.right - 120;
    Txt(s, Apxw.FontUiBold, m.left + 34, m.top + 4, "Task Subject", RGB(30, 40, 60));
    Txt(s, Apxw.FontUiBold, dueX, m.top + 4, "Due Date", RGB(30, 40, 60));
    Txt(s, Apxw.FontUiBold, priX, m.top + 4, "Priority", RGB(30, 40, 60));
    /* "Click here to add a new Task" */
    RECT qr = MakeRect(m.left, m.top + 26, m.right - m.left, 30);
    GdiFillRect(s, qr, RGB(240, 245, 252));
    GdiRoundFrame(s, InflateRectR(qr, -3), 0, Focus == 2 ? RGB(229, 195, 101) : RGB(190, 204, 224));
    QuickTask.Font = Apxw.FontUi; QuickTask.Color = RGB(0, 0, 0);
    if (QuickTask.Len || Focus == 2) OfcTextPaint(&QuickTask, s, (RECT){ qr.left + 34, qr.top + 6, qr.right - 10, qr.bottom - 5 }, Focus == 2, CaretOn);
    else TxtIn(s, Apxw.FontUi, (RECT){ qr.left + 30, qr.top, qr.right, qr.bottom }, "Click here to add a new Task", RGB(120, 130, 150), 0);
    RECT body = { m.left, m.top + 58, m.right, m.bottom };
    IntersectRect(&x, &clip, &body);
    GdiSetClip(s, &x);
    LONG today = OfcToday();
    if (!TaskCount) TxtIn(s, Apxw.FontUi, MakeRect(m.left, body.top + 20, m.right - m.left, 24), "There are no tasks. Type one above, or click New Task.", RGB(110, 116, 126), 1);
    for (ULONG k = 0; k < TaskCount; k++) {
        TASK *t = Tasks[k];
        RECT r = TaskRow(k);
        if (r.top > m.bottom) break;
        if ((int)k == SelTask) GdiFillRect(s, r, RGB(197, 222, 250));
        else if (w->Hot == EL_TASKROW + (int)k || w->Hot == EL_TASKCHK + (int)k) GdiFillRect(s, r, RGB(232, 242, 254));
        RECT cb = MakeRect(r.left + 10, r.top + 6, 14, 14);
        GdiFillRect(s, cb, RGB(255, 255, 255));
        GdiRoundFrame(s, cb, 0, RGB(110, 120, 140));
        if (t->Done) for (int q = 0; q < 7; q++) GdiFillRect(s, MakeRect(cb.left + 2 + q, cb.top + (q < 3 ? 5 + q : 10 - q), 2, 2), RGB(30, 120, 60));
        BOOLEAN late = !t->Done && t->Due && t->Due < today;
        ULONG ink = t->Done ? RGB(150, 150, 150) : late ? RGB(200, 30, 30) : RGB(20, 20, 20);
        RECT sr = { r.left + 34, r.top, dueX - 10, r.bottom };
        TxtIn(s, Apxw.FontUi, sr, t->Subject, ink, 0);
        if (t->Done) { LONG tw = MIN(FontMeasure(Apxw.FontUi, t->Subject), sr.right - sr.left - 8); GdiFillRect(s, MakeRect(sr.left + 4, r.top + 13, tw, 1), ink); }
        CHAR d[40];
        if (t->Due) OfcDateText(t->Due, d, sizeof(d)); else strcpy(d, "None");
        Txt(s, Apxw.FontUi, dueX, r.top + 5, d, ink);
        static const PCSTR pri[3] = { "Low", "Normal", "High" };
        Txt(s, Apxw.FontUi, priX, r.top + 5, pri[MIN(t->Priority, 2)], t->Priority == 2 ? RGB(200, 30, 30) : ink);
        GdiFillRect(s, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), RGB(226, 230, 236));
    }
    GdiSetClip(s, &clip);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT clip = s->Clip, x, cc = OfcContentRect(&Bar, c);
    if (IntersectRect(&x, &clip, &cc)) {
        GdiSetClip(s, &x);
        PaintNav(w, s);
        RECT m = Main(), mx;
        IntersectRect(&mx, &x, &m);
        GdiSetClip(s, &mx);
        if (View == V_MAIL) { PaintList(w, s); if (ReadingPane) PaintReading(w, s); }
        else if (View == V_CALENDAR) PaintCalendar(w, s);
        else if (View == V_CONTACTS) PaintContacts(w, s);
        else PaintTasks(w, s);
        GdiSetClip(s, &clip);
    }
    CHAR left[240], right[80];
    if (Status[0]) _snprintf(left, sizeof(left), "%s", Status);
    else if (View == V_MAIL) _snprintf(left, sizeof(left), "Items: %lu     Unread: %lu", MsgCount, Unread[Folder]);
    else if (View == V_CALENDAR) _snprintf(left, sizeof(left), "Items: %lu", ApptCount);
    else if (View == V_CONTACTS) _snprintf(left, sizeof(left), "Items: %lu", ContactCount);
    else _snprintf(left, sizeof(left), "Items: %lu", TaskCount);
    if (NetBusy) _snprintf(right, sizeof(right), "%s", NetStatus);
    else _snprintf(right, sizeof(right), "%s", AcctConfigured() ? "Connected" : "Mail on this computer");
    OfcPaintChrome(w, s, c, &Bar, left, right);
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ commands */
static MSGHDR *Cur(VOID) { return View == V_MAIL && Sel >= 0 && (ULONG)Sel < MsgCount ? &Msgs[Sel] : NULL; }
static VOID Respond(int Kind)              /* 0 reply, 1 reply all, 2 forward */
{
    MSGHDR *m = Cur();
    if (!m) return;
    CHAR subj[220], to[400] = "", cc[400] = "", when[64], tm[16];
    PCSTR base = m->Subject;
    while (!_strnicmp(base, "RE: ", 4) || !_strnicmp(base, "FW: ", 4) || !_strnicmp(base, "Fwd: ", 5)) base += base[2] == 'd' ? 5 : 4;
    _snprintf(subj, sizeof(subj), "%s %s", Kind == 2 ? "FW:" : "RE:", base);
    if (Kind < 2) _snprintf(to, sizeof(to), "%s", Folder == F_SENT ? m->To : m->From);
    if (Kind == 1) {
        /* everyone else, without me */
        CHAR list[24][160], mine[200], me[160];
        MyAddress(mine, sizeof(mine));
        AddressOnly(mine, me, sizeof(me));
        CHAR all[700];
        _snprintf(all, sizeof(all), "%s, %s", m->To, m->Cc);
        ULONG n = SplitAddresses(all, list, 24);
        for (ULONG i = 0; i < n; i++) {
            CHAR a[160];
            AddressOnly(list[i], a, sizeof(a));
            if (!OfcStrICmp(a, me)) continue;
            ULONG l = (ULONG)strlen(cc);
            _snprintf(cc + l, sizeof(cc) - l, "%s%s", l ? ", " : "", list[i]);
        }
    }
    OfcDateLong(m->Day, when, sizeof(when));
    TimeText(m->Minute, tm, sizeof(tm));
    OFC_BUF b = { 0 };
    OfcPrintf(&b, "\n\n-----Original Message-----\nFrom: %s\nSent: %s %s\nTo: %s\n", m->From, when, tm, m->To);
    if (m->Cc[0]) OfcPrintf(&b, "Cc: %s\n", m->Cc);
    OfcPrintf(&b, "Subject: %s\n\n", m->Subject);
    if (Body.Text) OfcPuts(&b, Body.Text);
    OfcPut(&b, "", 1);
    ItemOpenMail(to, cc, subj, b.Data ? b.Data : "", NULL);
    OfcBufFree(&b);
}
static VOID DeleteMsg(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    MSGHDR *m = Cur();
    if (!m || Button != 0) return;
    WCHAR dir[260], p[300];
    FolderPath(Folder, dir, ARRAYSIZE(dir));
    ShJoinPath(p, ARRAYSIZE(p), dir, m->File);
    OfcDeleteFile(p);
    Reload(FALSE);
    ShInvalidateWindow(&Win);
}
static VOID EmptyDone(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    MSGHDR *l;
    ULONG n = LoadFolder(F_DELETED, &l);
    WCHAR dir[260];
    FolderPath(F_DELETED, dir, ARRAYSIZE(dir));
    for (ULONG i = 0; i < n; i++) { WCHAR p[300]; ShJoinPath(p, ARRAYSIZE(p), dir, l[i].File); OfcDeleteFile(p); }
    if (l) ExFreePool(l);
    Reload(FALSE);
    ShInvalidateWindow(&Win);
}
static VOID DeleteCurrent(VOID)
{
    static PCSTR const yn[] = { "Yes", "No" };
    if (View == V_MAIL) {
        MSGHDR *m = Cur();
        if (!m) return;
        if (Folder == F_DELETED) { ShMessageBox(&Win, "Apex Mail", "This item will be permanently deleted. Do you want to continue?", MB_ICON_WARNING, yn, 2, 0, 1, DeleteMsg, NULL); return; }
        /* the next one gets picked */
        int next = -1;
        for (ULONG r = 0; r < RowCount; r++) if (!Rows[r].Heading && (int)Rows[r].Msg == Sel) {
            for (ULONG k = r + 1; k < RowCount && next < 0; k++) if (!Rows[k].Heading) next = (int)k;
            if (next < 0) for (LONG k = (LONG)r - 1; k >= 0 && next < 0; k--) if (!Rows[k].Heading) next = (int)k;
        }
        WCHAR nextFile[48] = L"";
        if (next >= 0) wcscpy(nextFile, Msgs[Rows[next].Msg].File);
        MoveMessage(Folder, m->File, F_DELETED);
        Reload(FALSE);
        for (ULONG i = 0; i < MsgCount; i++) if (!_wcsicmp(Msgs[i].File, nextFile)) Pick((int)i);
    } else if (View == V_CALENDAR && SelAppt >= 0 && (ULONG)SelAppt < ApptCount) {
        if (Appts[SelAppt]->Notes) ExFreePool(Appts[SelAppt]->Notes);
        ExFreePool(Appts[SelAppt]);
        memmove(&Appts[SelAppt], &Appts[SelAppt + 1], sizeof(PVOID) * (ApptCount - SelAppt - 1));
        ApptCount--; SelAppt = -1; ItemsSave();
    } else if (View == V_CONTACTS && SelCard >= 0 && (ULONG)SelCard < ContactCount) {
        if (Contacts[SelCard]->Notes) ExFreePool(Contacts[SelCard]->Notes);
        ExFreePool(Contacts[SelCard]);
        memmove(&Contacts[SelCard], &Contacts[SelCard + 1], sizeof(PVOID) * (ContactCount - SelCard - 1));
        ContactCount--; SelCard = -1; ItemsSave();
    } else if (View == V_TASKS && SelTask >= 0 && (ULONG)SelTask < TaskCount) {
        if (Tasks[SelTask]->Notes) ExFreePool(Tasks[SelTask]->Notes);
        ExFreePool(Tasks[SelTask]);
        memmove(&Tasks[SelTask], &Tasks[SelTask + 1], sizeof(PVOID) * (TaskCount - SelTask - 1));
        TaskCount--; SelTask = -1; ItemsSave();
    }
}
static ULONG AttachIndex;
static VOID SaveAttDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File || AttachIndex >= Body.AttCount) return;
    NTSTATUS st = IoWriteWholeFile(File, Body.Att[AttachIndex].Data, Body.Att[AttachIndex].Len);
    _snprintf(Status, sizeof(Status), NT_SUCCESS(st) ? "Saved the attachment." : "The attachment couldn't be saved.");
    if (NT_SUCCESS(st)) ShFilesChanged();
    ShInvalidateWindow(&Win);
}
static VOID SaveAttachment(ULONG i)
{
    if (i >= Body.AttCount) return;
    AttachIndex = i;
    WCHAR f[260], n[140];
    OfcDocumentsFolder(f, ARRAYSIZE(f));
    OfcToWide(n, 128, Body.Att[i].Name, (ULONG)strlen(Body.Att[i].Name));
    ShFileDialogEx(&Win, TRUE, "Save Attachment", f, n, NULL, "Where to save the attachment", SaveAttDone, NULL);
}
static VOID SendReceive(BOOLEAN Send, BOOLEAN Receive)
{
    if (NetBusy) return;
    if (!AcctConfigured()) {
        Counts();
        _snprintf(Status, sizeof(Status), WaitingN[F_OUTBOX] ? "Messages are waiting in the Outbox. Set up an account (Account Settings) to send mail outside this computer."
                                                             : "Mail between the accounts on this computer arrives by itself. For Internet mail, set up an account in Account Settings.");
        Reload(TRUE);
        return;
    }
    NetStart(Send, Receive, FALSE);
    LastAuto = ShTicks();
}

static VOID Execute(OFC_COMMAND *c)
{
    RECT r = c->Anchor;
    if (c->Kind == OFC_CMD_EXIT) { ShRequestClose(&Win); return; }
    if (c->Kind != OFC_CMD_ITEM) return;
    Status[0] = 0;
    switch (c->Id) {
    case ID_NEWMAIL: ItemOpenMail("", "", "", "", NULL); break;
    case ID_NEWITEMS: { static PCSTR const m[] = { "E-mail Message", "Appointment", "Contact", "Task" }; OfcMenu(&Win, r.left, r.bottom, m, 4, M_NEWITEMS, -1); break; }
    case ID_NEWAPPT: ItemOpenAppt(-1, CalDay, OfcNowMinutes() / 60 * 60 + 60); break;
    case ID_NEWCONTACT: ItemOpenContact(-1); break;
    case ID_NEWTASK: ItemOpenTask(-1); break;
    case ID_DELETE: DeleteCurrent(); break;
    case ID_REPLY: Respond(0); break;
    case ID_REPLYALL: Respond(1); break;
    case ID_FORWARD: Respond(2); break;
    case ID_MOVE: if (Cur()) { static PCSTR names[F_COUNT]; for (ULONG f = 0; f < F_COUNT; f++) names[f] = FolderNames[f]; OfcMenu(&Win, r.left, r.bottom, names, F_COUNT, M_MOVE, (int)Folder); } break;
    case ID_UNREAD: if (Cur()) { Cur()->Read = !Cur()->Read; SaveFlags(Folder, Msgs, MsgCount); Counts(); } break;
    case ID_FLAG: if (Cur()) { Cur()->Flag = !Cur()->Flag; SaveFlags(Folder, Msgs, MsgCount); } break;
    case ID_SEARCH: Focus = 1; OfcTextSelectAll(&Search); CaretOn = TRUE; CaretAt = ShTicks(); break;
    case ID_SENDRECV: SendReceive(TRUE, TRUE); break;
    case ID_SENDALL: SendReceive(TRUE, FALSE); break;
    case ID_UPDATE: SendReceive(FALSE, TRUE); break;
    case ID_ACCOUNT: ItemOpenAccount(); break;
    case ID_READPANE: ReadingPane = !ReadingPane; break;
    case ID_BYDATE: case ID_BYFROM: case ID_BYSUBJECT: Arrange = c->Id - ID_BYDATE; Reload(TRUE); break;
    case ID_TODAY: CalDay = OfcToday(); break;
    case ID_DAY: CalMode = 0; break;
    case ID_WEEK: CalMode = 1; break;
    case ID_MONTH: CalMode = 2; break;
    case ID_EMAILCONTACT:
        if (SelCard >= 0 && (ULONG)SelCard < ContactCount && Contacts[SelCard]->Email[0]) {
            CHAR to[220];
            _snprintf(to, sizeof(to), "%s <%s>", Contacts[SelCard]->Name, Contacts[SelCard]->Email);
            ItemOpenMail(to, "", "", "", NULL);
        }
        break;
    case ID_COMPLETE: if (SelTask >= 0 && (ULONG)SelTask < TaskCount) { Tasks[SelTask]->Done = !Tasks[SelTask]->Done; ItemsSave(); } break;
    case ID_EMPTYTRASH: { static PCSTR const yn[] = { "Yes", "No" }; ShMessageBox(&Win, "Apex Mail", "Everything in the Deleted Items folder will be permanently deleted. Do you want to continue?", MB_ICON_WARNING, yn, 2, 0, 1, EmptyDone, NULL); break; }
    }
    ShInvalidateWindow(&Win);
}

static VOID GetState(int Id, OFC_STATE *s)
{
    switch (Id) {
    case ID_CTX_MAIL: s->Checked = View == V_MAIL; break;
    case ID_CTX_CAL: s->Checked = View == V_CALENDAR; break;
    case ID_CTX_CONTACTS: s->Checked = View == V_CONTACTS; break;
    case ID_CTX_TASKS: s->Checked = View == V_TASKS; break;
    case ID_REPLY: case ID_REPLYALL: case ID_FORWARD: case ID_MOVE: case ID_UNREAD: s->Disabled = !Cur(); break;
    case ID_FLAG: s->Disabled = !Cur(); s->Checked = Cur() && Cur()->Flag; break;
    case ID_DELETE: s->Disabled = View == V_MAIL ? !Cur() : View == V_CALENDAR ? SelAppt < 0 : View == V_CONTACTS ? SelCard < 0 : SelTask < 0; break;
    case ID_READPANE: s->Checked = ReadingPane; break;
    case ID_BYDATE: case ID_BYFROM: case ID_BYSUBJECT: s->Checked = Arrange == Id - ID_BYDATE; break;
    case ID_DAY: case ID_WEEK: case ID_MONTH: s->Checked = CalMode == Id - ID_DAY; break;
    case ID_EMAILCONTACT: s->Disabled = SelCard < 0; break;
    case ID_COMPLETE: s->Disabled = SelTask < 0; break;
    case ID_SENDRECV: case ID_SENDALL: case ID_UPDATE: s->Disabled = NetBusy != 0; break;
    }
}
static CHAR InfoBuf[600];
static PCSTR Info(VOID)
{
    CHAR where[260] = "No disk: mail can't be kept";
    if (StoreOk) ShUtf16ToUtf8(where, sizeof(where), StoreRoot, (ULONG)wcslen(StoreRoot));
    CHAR me[200];
    MyAddress(me, sizeof(me));
    _snprintf(InfoBuf, sizeof(InfoBuf), "Account\t%s\nIncoming\t%s\nOutgoing\t%s\nMail store\t%s\nItems\t%lu appointments, %lu contacts, %lu tasks\nAccount Settings\tOn the Send / Receive tab",
              me, Acct.ImapHost[0] ? Acct.ImapHost : "Mail on this computer", Acct.SmtpHost[0] ? Acct.SmtpHost : "Mail on this computer", where, ApptCount, ContactCount, TaskCount);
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
    RECT n = NavRect();
    if (PtInRect(&n, x, y)) {
        for (int i = 0; i < 4; i++) { RECT b = NavBtn(i); if (PtInRect(&b, x, y)) return EL_NAVBTN + i; }
        if (View == V_MAIL) {
            static const int order[F_COUNT] = { F_INBOX, F_DRAFTS, F_SENT, F_DELETED, F_JUNK, F_OUTBOX };
            LONG yy = n.top + 54;
            for (int k = 0; k < F_COUNT; k++) { if (y >= yy && y < yy + 22) return EL_FOLDER + order[k]; yy += 23; }
        } else if (View == V_CALENDAR) {
            LONG yy = n.top + 32;
            if (y >= yy && y < yy + 20) return x < n.left + NAV_W / 2 ? EL_MINIPREV : EL_MININEXT;
            LONG cw = (NAV_W - 17) / 7, gy = yy + 39;
            if (y >= gy && y < gy + 6 * 17 && x >= n.left + 8 && x < n.left + 8 + cw * 7) return EL_MINIDAY + (y - gy) / 17 * 7 + (x - n.left - 8) / cw;
        }
        return 0;
    }
    RECT m = Main();
    if (!PtInRect(&m, x, y)) return 0;
    if (View == V_MAIL) {
        RECT l = ListRect();
        if (PtInRect(&l, x, y)) {
            RECT sr = SearchRect();
            if (PtInRect(&sr, x, y)) return EL_SEARCH;
            if (y >= l.top + 36 && y < l.top + 60) return EL_ARRANGE;
            if (y < l.top + 61) return 0;
            for (ULONG r = 0; r < RowCount; r++) { RECT rr = RowRect(r); if (rr.top > l.bottom) break; if (PtInRect(&rr, x, y) && !Rows[r].Heading) return EL_MSG + (int)r; }
            return 0;
        }
        RECT rr = ReadRect();
        for (ULONG i = 0; i < Body.AttCount; i++) { RECT a = AttachRect(i, rr); if (PtInRect(&a, x, y)) return EL_ATTACH + (int)i; }
        return EL_READING;
    }
    if (View == V_CALENDAR) {
        if (y < m.top + 38) {
            if (x >= m.left + 10 && x < m.left + 34) return EL_CALPREV;
            if (x >= m.left + 38 && x < m.left + 62) return EL_CALNEXT;
            return 0;
        }
        if (CalMode == 2) {
            for (int k = 0; k < 42; k++) {
                RECT cr = MonthCell(k);
                if (!PtInRect(&cr, x, y)) continue;
                LONG day = MonthStart() + k, ay = cr.top + 20;
                for (ULONG a = 0; a < ApptCount; a++) { if (Appts[a]->Day != day) continue; if (ay + 17 > cr.bottom - 2) break; if (y >= ay && y < ay + 16) return EL_APPT + (int)a; ay += 18; }
                return EL_DAYCELL + k;
            }
            return 0;
        }
        for (ULONG a = 0; a < ApptCount; a++) {
            if (Appts[a]->Day < WeekStart() || Appts[a]->Day >= WeekStart() + Columns()) continue;
            RECT ar = ApptRect(Appts[a]);
            if (PtInRect(&ar, x, y)) return EL_APPT + (int)a;
        }
        RECT sa = SlotArea();
        if (x >= sa.left && x < sa.right && y >= sa.top) {
            LONG col = (x - sa.left) / ((sa.right - sa.left) / Columns()), slot = (y - sa.top + CalScroll) / SLOT_H;
            if (slot >= 0 && slot < 48) return EL_SLOT + (int)col * 64 + (int)slot;
        }
        return 0;
    }
    if (View == V_CONTACTS) {
        RECT sr = MakeRect(m.left + 14, m.top + 8, 300, 24);
        if (PtInRect(&sr, x, y)) return EL_SEARCH;
        if (y < m.top + 40) return 0;
        for (ULONG k = 0; k < ShownCount; k++) { RECT r = CardRect(k); if (PtInRect(&r, x, y)) return EL_CARD + (int)k; }
        return 0;
    }
    if (y >= m.top + 26 && y < m.top + 56) return EL_QUICKTASK;
    if (y < m.top + 58) return 0;
    for (ULONG k = 0; k < TaskCount; k++) { RECT r = TaskRow(k); if (PtInRect(&r, x, y)) return x < r.left + 30 ? EL_TASKCHK + (int)k : EL_TASKROW + (int)k; }
    return 0;
}

static VOID OpenSelected(VOID)
{
    MSGHDR *m = Cur();
    if (!m) return;
    if (Folder == F_DRAFTS || Folder == F_OUTBOX) {
        WCHAR dir[260], p[300];
        FolderPath(Folder, dir, ARRAYSIZE(dir));
        ShJoinPath(p, ARRAYSIZE(p), dir, m->File);
        ItemOpenMail(m->To, m->Cc, m->Subject, Body.Text ? Body.Text : "", p);
    }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id != EL_SEARCH && id != EL_QUICKTASK) Focus = 0;
    Status[0] = 0;
    if (id >= EL_NAVBTN && id < EL_NAVBTN + 4) {
        View = id - EL_NAVBTN;
        OfcTextSet(&Search, "", 0);
        if (View == V_MAIL) Reload(TRUE);
        Bar.Tab = 0;
        UpdateTitle();
        return;
    }
    if (id >= EL_FOLDER && id < EL_FOLDER + F_COUNT) { GoFolder((ULONG)(id - EL_FOLDER)); ShInvalidateWindow(w); return; }
    if (id == EL_SEARCH) {
        Focus = 1;
        RECT sr = View == V_MAIL ? SearchRect() : MakeRect(Main().left + 14, Main().top + 8, 300, 24);
        OfcTextClick(&Search, (RECT){ sr.left + 5, sr.top + 2, sr.right - 22, sr.bottom - 1 }, x, y, FALSE, Dbl);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_ARRANGE) { static PCSTR const m[] = { "Date", "From", "Subject" }; OfcMenu(w, x, y, m, 3, M_MOVE + 50, Arrange); return; }
    if (id >= EL_MSG && id < EL_MSG + 0x10000) {
        ULONG r = (ULONG)(id - EL_MSG);
        if (r < RowCount && !Rows[r].Heading) { if ((int)Rows[r].Msg != Sel) Pick((int)Rows[r].Msg); if (Dbl) OpenSelected(); }
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_ATTACH && id < EL_ATTACH + 16) { SaveAttachment((ULONG)(id - EL_ATTACH)); return; }
    if (id == EL_CALPREV || id == EL_CALNEXT || id == EL_MINIPREV || id == EL_MININEXT) {
        int dir = id == EL_CALPREV || id == EL_MINIPREV ? -1 : 1;
        if (CalMode == 2 || id >= EL_MINIPREV) {
            LONG yy, mm, dd;
            OfcDateParts(CalDay, &yy, &mm, &dd);
            mm += dir;
            if (mm < 1) { mm = 12; yy--; } else if (mm > 12) { mm = 1; yy++; }
            CalDay = OfcDateMake(yy, mm, MIN(dd, OfcDaysInMonth(yy, mm)));
        } else CalDay += dir * (CalMode == 1 ? 7 : 1);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_MINIDAY && id < EL_MINIDAY + 42) {
        LONG yy, mm, dd;
        OfcDateParts(CalDay, &yy, &mm, &dd);
        LONG f = OfcDateMake(yy, mm, 1);
        CalDay = f - OfcWeekday(f) + (id - EL_MINIDAY);
        if (CalMode == 2 && Dbl) CalMode = 0;
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_DAYCELL && id < EL_DAYCELL + 42) {
        CalDay = MonthStart() + (id - EL_DAYCELL);
        SelAppt = -1;
        if (Dbl) ItemOpenAppt(-1, CalDay, 9 * 60);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_SLOT && id < EL_SLOT + 7 * 64) {
        int col = (id - EL_SLOT) / 64, slot = (id - EL_SLOT) % 64;
        CalDay = WeekStart() + col;
        SelAppt = -1;
        if (Dbl) ItemOpenAppt(-1, CalDay, slot * 30);
        ShInvalidateWindow(w);
        return;
    }
    if (id >= EL_APPT && id < EL_APPT + MAX_ITEMS) { SelAppt = id - EL_APPT; if (Dbl) ItemOpenAppt(SelAppt, 0, 0); ShInvalidateWindow(w); return; }
    if (id >= EL_CARD && id < EL_CARD + MAX_ITEMS) { ULONG k = (ULONG)(id - EL_CARD); if (k < ShownCount) { SelCard = (int)Shown[k]; if (Dbl) ItemOpenContact(SelCard); } ShInvalidateWindow(w); return; }
    if (id >= EL_TASKCHK && id < EL_TASKCHK + MAX_ITEMS) { ULONG k = (ULONG)(id - EL_TASKCHK); if (k < TaskCount) { Tasks[k]->Done = !Tasks[k]->Done; SelTask = (int)k; ItemsSave(); } ShInvalidateWindow(w); return; }
    if (id >= EL_TASKROW && id < EL_TASKROW + MAX_ITEMS) { SelTask = id - EL_TASKROW; if (Dbl) ItemOpenTask(SelTask); ShInvalidateWindow(w); return; }
    if (id == EL_QUICKTASK) { Focus = 2; CaretOn = TRUE; CaretAt = ShTicks(); ShInvalidateWindow(w); return; }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
    ShInvalidateWindow(w);
}

static VOID ContextMenu(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id >= EL_MSG && id < EL_MSG + 0x10000) {
        ULONG r = (ULONG)(id - EL_MSG);
        if (r < RowCount && !Rows[r].Heading && (int)Rows[r].Msg != Sel) Pick((int)Rows[r].Msg);
        static PCSTR const m[] = { "Reply", "Reply All", "Forward", "Mark as Unread", "Follow Up", "Delete" };
        OfcMenu(w, x, y, m, 6, M_MOVE + 60, -1);
        ShInvalidateWindow(w);
    } else if (id == EL_FOLDER + F_DELETED) {
        static PCSTR const m[] = { "Empty Folder" };
        OfcMenu(w, x, y, m, 1, M_MOVE + 70, -1);
    }
}

static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (Cmd >= M_NEWITEMS && Cmd < M_NEWITEMS + 4) {
        static const int ids[4] = { ID_NEWMAIL, ID_NEWAPPT, ID_NEWCONTACT, ID_NEWTASK };
        c.Id = ids[Cmd - M_NEWITEMS];
        Execute(&c);
    } else if (Cmd >= M_MOVE && Cmd < M_MOVE + F_COUNT && Cur()) {
        ULONG to = (ULONG)(Cmd - M_MOVE);
        if (to != Folder) { MoveMessage(Folder, Cur()->File, to); Reload(FALSE); }
    } else if (Cmd >= M_MOVE + 50 && Cmd < M_MOVE + 53) { Arrange = Cmd - M_MOVE - 50; Reload(TRUE); }
    else if (Cmd >= M_MOVE + 60 && Cmd < M_MOVE + 66) {
        static const int ids[6] = { ID_REPLY, ID_REPLYALL, ID_FORWARD, ID_UNREAD, ID_FLAG, ID_DELETE };
        c.Id = ids[Cmd - M_MOVE - 60];
        if (c.Id == ID_UNREAD && Cur()) Cur()->Read = TRUE;   /* "Mark as Unread" from the menu always means unread */
        Execute(&c);
    } else if (Cmd == M_MOVE + 70) { c.Id = ID_EMPTYTRASH; Execute(&c); }
    ShInvalidateWindow(w);
}

static VOID MoveSel(int Dir)
{
    for (ULONG r = 0; r < RowCount; r++) if (!Rows[r].Heading && (int)Rows[r].Msg == Sel) {
        for (LONG k = (LONG)r + Dir; k >= 0 && (ULONG)k < RowCount; k += Dir) if (!Rows[k].Heading) {
            Pick((int)Rows[k].Msg);
            RECT rr = RowRect((ULONG)k), l = ListRect();
            if (rr.top < l.top + 61) ListTop -= l.top + 61 - rr.top;
            if (rr.bottom > l.bottom) ListTop += rr.bottom - l.bottom;
            return;
        }
        return;
    }
    if (RowCount) for (ULONG r = 0; r < RowCount; r++) if (!Rows[r].Heading) { Pick((int)Rows[r].Msg); return; }
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (k->Code == 0x43 && !k->Shift) { c.Id = ID_SENDRECV; Execute(&c); return; }   /* F9 */
    if (k->Code == 0x43 && k->Shift) { c.Id = ID_UPDATE; Execute(&c); return; }
    if (Focus == 1) {
        if (k->Code == 0x01) { OfcTextSet(&Search, "", 0); Focus = 0; }
        else { OfcTextKey(&Search, k); }
        if (OfcTextChanged(&Search) || k->Code == 0x01) { if (View == V_MAIL) { BuildRows(); ListTop = 0; } }
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (Focus == 2) {
        if (k->Code == 0x01) { OfcTextSet(&QuickTask, "", 0); Focus = 0; }
        else if (k->Ch == '\n') {
            if (QuickTask.Len && TaskCount < MAX_ITEMS) {
                TASK *t = OfcAlloc(sizeof(TASK));
                if (t) { _snprintf(t->Subject, sizeof(t->Subject), "%.*s", (int)QuickTask.Len, QuickTask.Text); t->Priority = 1; t->Notes = OfcStrDup(""); memmove(&Tasks[1], &Tasks[0], sizeof(PVOID) * TaskCount); Tasks[0] = t; TaskCount++; ItemsSave(); }
            }
            OfcTextSet(&QuickTask, "", 0);
        } else OfcTextKey(&QuickTask, k);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (k->Ctrl) {
        switch (k->Code) {
        case 0x31: c.Id = View == V_MAIL ? ID_NEWMAIL : View == V_CALENDAR ? ID_NEWAPPT : View == V_CONTACTS ? ID_NEWCONTACT : ID_NEWTASK; break;
        case 0x13: c.Id = k->Shift ? ID_REPLYALL : ID_REPLY; break;
        case 0x21: c.Id = ID_FORWARD; break;
        case 0x20: c.Id = ID_DELETE; break;
        case 0x12: c.Id = ID_SEARCH; break;
        case 0x16: if (Cur()) { Cur()->Read = FALSE; SaveFlags(Folder, Msgs, MsgCount); Counts(); } ShInvalidateWindow(w); return;
        case 0x10: if (Cur()) { Cur()->Read = TRUE; SaveFlags(Folder, Msgs, MsgCount); Counts(); } ShInvalidateWindow(w); return;
        case 0x02: case 0x03: case 0x04: case 0x05: View = k->Code - 0x02; Bar.Tab = 0; if (View == V_MAIL) Reload(TRUE); UpdateTitle(); return;
        default: return;
        }
        Execute(&c);
        return;
    }
    if (k->Code == 0x53) { c.Id = ID_DELETE; Execute(&c); return; }
    if (View == V_MAIL) {
        if (k->Code == 0x48) MoveSel(-1);
        else if (k->Code == 0x50) MoveSel(1);
        else if (k->Ch == '\n') OpenSelected();
        else if (k->Ch == ' ') Reading.ScrollY += 200;
    } else if (View == V_CALENDAR) {
        if (k->Code == 0x4B) CalDay--;
        else if (k->Code == 0x4D) CalDay++;
        else if (k->Code == 0x48) CalDay -= CalMode == 2 ? 7 : 0;
        else if (k->Code == 0x50) CalDay += CalMode == 2 ? 7 : 0;
        else if (k->Ch == '\n') { if (SelAppt >= 0) ItemOpenAppt(SelAppt, 0, 0); else ItemOpenAppt(-1, CalDay, 9 * 60); }
    } else if (View == V_TASKS) {
        if (k->Code == 0x48 && SelTask > 0) SelTask--;
        else if (k->Code == 0x50 && SelTask + 1 < (int)TaskCount) SelTask++;
        else if (k->Code == 0x52) { c.Id = ID_COMPLETE; Execute(&c); return; }
        else if (k->Ch == '\n' && SelTask >= 0) ItemOpenTask(SelTask);
    }
    ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    if (OfcListWheel(w, Delta)) return;
    if (View == V_MAIL) {
        RECT l = ListRect();
        if (ShMouseX < l.right) { LONG total = 0; for (ULONG r = 0; r < RowCount; r++) total += Rows[r].Heading ? GROUP_H : ITEM_H; ListTop = CLAMP(ListTop - Delta * 66, 0, MAX(0, total - (l.bottom - l.top - 62))); }
        else Reading.ScrollY = MAX(0, Reading.ScrollY - Delta * 60);
    } else if (View == V_CALENDAR) {
        if (CalMode == 2) { LONG yy, mm, dd; OfcDateParts(CalDay, &yy, &mm, &dd); mm -= Delta > 0 ? 1 : -1; if (mm < 1) { mm = 12; yy--; } if (mm > 12) { mm = 1; yy++; } CalDay = OfcDateMake(yy, mm, 1); }
        else { RECT sa = SlotArea(); CalScroll = CLAMP(CalScroll - Delta * 66, 0, MAX(0, 48 * SLOT_H - (sa.bottom - sa.top))); }
    } else if (View == V_CONTACTS) CardTop = MAX(0, CardTop - Delta * 60);
    else TaskTop = MAX(0, TaskTop - Delta * 52);
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (Focus && ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
    if (NetDone && !NetTesting) {
        NetDone = 0;
        _snprintf(Status, sizeof(Status), "%s", NetStatus);
        Reload(TRUE);
        if (NetNew && !ShIsActive(w)) { CHAR t[80]; _snprintf(t, sizeof(t), NetNew == 1 ? "You have 1 new message." : "You have %lu new messages.", NetNew); ShNotify("Apex Mail", t); }
        ShInvalidateWindow(w);
    }
    if (NetBusy) { static ULONGLONG last; if (ShTicks() - last > 400) { last = ShTicks(); ShInvalidateWindow(w); } }
    /* mail from the other accounts on this computer, and Send/Receive every 15 minutes */
    if (ShTicks() - LastPoll > 15000) {
        LastPoll = ShTicks();
        ULONG before = Unread[F_INBOX];
        Counts();
        if (Unread[F_INBOX] != before) {
            if (Folder == F_INBOX && View == V_MAIL) Reload(TRUE);
            if (Unread[F_INBOX] > before && !ShIsActive(w)) ShNotify("Apex Mail", "You have new mail.");
            ShInvalidateWindow(w);
        }
    }
    if (AcctConfigured() && !NetBusy && ShTicks() - LastAuto > 15 * 60 * 1000) SendReceive(TRUE, TRUE);
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (ItemIsOpen()) { ShBringToFront(&ItemWin); ShRequestClose(&ItemWin); if (ItemIsOpen()) return FALSE; }
    return TRUE;
}

/* the first time: a welcome message, as Outlook leaves one */
static VOID Welcome(VOID)
{
    WCHAR marker[300];
    ShJoinPath(marker, ARRAYSIZE(marker), StoreRoot, L"welcome.done");
    PVOID d;
    ULONG n;
    if (NT_SUCCESS(IoReadWholeFile(marker, &d, &n))) { ExFreePool(d); return; }
    IoWriteWholeFile(marker, "1", 1);
    CHAR me[200], from[200], dom[80];
    MyAddress(me, sizeof(me));
    AddressOnly(me, from, sizeof(from));
    PCSTR at = strchr(from, '@');
    _snprintf(dom, sizeof(dom), "%s", at ? at + 1 : "apexos");
    CHAR sender[160];
    _snprintf(sender, sizeof(sender), "Apex Mail <apexmail@%s>", dom);
    OFC_BUF b = { 0 };
    BuildMessage(&b, sender, me, NULL, "Welcome to Apex Mail",
                 "Welcome to Apex Mail, your e-mail, calendar, contacts and tasks in one place.\n\n"
                 "Mail to the other people who use this computer works right away: send it to their account name, like \"Ann\", or to ann@this-computer's-name.\n\n"
                 "To get your Internet mail here too, go to the Send / Receive tab and click Account Settings. Apex Mail uses IMAP for the mail coming in and SMTP for the mail going out, "
                 "and keeps them private with TLS (ports 993 and 465).\n\n"
                 "A few things to try:\n"
                 "* Click Calendar at the bottom left to plan your week, and double-click a day to add an appointment.\n"
                 "* Keep the people you write to in Contacts, as business cards.\n"
                 "* Type into \"Click here to add a new Task\" in Tasks to keep a to-do list.\n\n"
                 "Enjoy!\nThe Apex Office team\n", NULL, 0, NULL);
    WCHAR inbox[260];
    FolderPath(F_INBOX, inbox, ARRAYSIZE(inbox));
    if (b.Data) StoreMessage(inbox, b.Data, b.Len, NULL, FALSE);
    OfcBufFree(&b);
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        OfcInit(&Bar, Args);
        OfcTextInit(&Reading, NULL);
        OfcTextInit(&Search, NULL);
        OfcTextInit(&QuickTask, NULL);
        Search.SingleLine = QuickTask.SingleLine = TRUE;
        StoreInit();
        AcctLoad();
        ItemsLoad();
        if (StoreOk) Welcome();
        CalDay = OfcToday();
        Win.Icon = ShIcons.Doc16;
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Args->Folder, L"MAIL16.AIM");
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
        Win.Wheel = Wheel;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.ContextMenu = ContextMenu;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
        ItemInit(Args);
        GoFolder(F_INBOX);
        if (!StoreOk) _snprintf(Status, sizeof(Status), "There's no disk to keep mail on: messages and items last until Apex Mail closes.");
        if (AcctConfigured()) SendReceive(TRUE, TRUE);
    }
    if (Args->Document && !wcscmp(Args->Document, L"/compose-clipboard")) {
        ULONG n;
        PCSTR t = ShGetClipboardText(&n);
        PCHAR body = t ? OfcStrDupN(t, n) : NULL;
        ItemOpenMail("", "", "", body ? body : "", NULL);
        if (body) ExFreePool(body);
    } else if (Args->Document && Args->Document[0]) {
        /* mailto: */
        CHAR to[300];
        ShUtf16ToUtf8(to, sizeof(to), Args->Document, (ULONG)wcslen(Args->Document));
        if (!_strnicmp(to, "mailto:", 7)) ItemOpenMail(to + 7, "", "", "", NULL);
    }
    OfcOpen(&Bar, &Win, Args);                  /* the splash first, the first time (Milestone 29) */
    return STATUS_SUCCESS;
}
