/*
 * mailitem.c - Apex Mail's item window: a message being written, an appointment, a contact,
 * a task, or the account settings. Like Outlook 2010's inspectors, it's a window of its own
 * with its own Ribbon.
 */
#include "mail.h"

SHWINDOW ItemWin;
#define Win ItemWin
static const OFC_APP App = { "Apex Mail", RGB(36, 99, 166), RGB(22, 72, 128), OBS_INFO | OBS_CLOSE | OBS_HELP, NULL, 0, G_MAILAPP, "E-mail, calendar, contacts and tasks" };

#define MAXF 10
typedef struct { PCSTR Label; OFC_TEXT T; BOOLEAN Multi; } IFIELD;
static IFIELD F[MAXF];
static ULONG FCount;
static int Kind, Index, Focus;
static BOOLEAN Modified, CaretOn = TRUE, AllDay, Done;
static UCHAR Priority = 1;
static ULONGLONG CaretAt;
static ATTACH Att[16];
static ULONG AttCount;
static WCHAR DraftFile[300];
static CHAR Title[200], Status[220];
static OFC_BAR Bar;
static LONG BodyTop;

enum {
    ID_SAVECLOSE = OFC_FIRST, ID_DELETE, ID_PASTE, ID_CUT, ID_COPY, ID_ADDRBOOK, ID_CHECKNAMES, ID_ATTACH, ID_SAVEDRAFT, ID_ALLDAY, ID_EMAIL,
    ID_COMPLETE, ID_HIGH, ID_LOW, ID_TEST, ID_PRESETS, ID_SEND, ID_CTX_MAIL, ID_CTX_APPT, ID_CTX_CONTACT, ID_CTX_TASK, ID_CTX_ACCOUNT,
};
enum { M_ADDR = 2000, M_PRESET = 2100 };
enum { EL_FIELD = 3000, EL_SEND = 3100, EL_TO, EL_CC, EL_ATT = 3110, EL_ALLDAY = 3130, EL_DONE, EL_HIGH, EL_LOW };

static const OFC_ITEM ClipItems[] = {
    { ID_PASTE, OB_BUTTON, G_PASTE, OF_LARGE, "Paste", 0, "Paste (Ctrl+V)" },
    { ID_CUT, OB_BUTTON, G_CUT, 0, "Cut", 0, "Cut (Ctrl+X)" },
    { ID_COPY, OB_BUTTON, G_COPY, OF_ROW, "Copy", 0, "Copy (Ctrl+C)" },
};
static const OFC_ITEM NameItems[] = {
    { ID_ADDRBOOK, OB_MENU, G_PEOPLE, OF_LARGE, "Address\nBook", 0, "Address Book\nPick someone from Contacts." },
    { ID_CHECKNAMES, OB_BUTTON, G_CONTACT, OF_LARGE, "Check\nNames", 0, "Check Names (Ctrl+K)\nTurn the names typed into addresses, from Contacts and this computer's accounts." },
};
static const OFC_ITEM IncItems[] = { { ID_ATTACH, OB_BUTTON, G_ATTACH, OF_LARGE, "Attach\nFile", 0, "Attach File\nSend a file with the message." } };
static const OFC_GROUP MsgGroups[] = { OFC_GROUP_OF("Clipboard", ClipItems, 0), OFC_GROUP_OF("Names", NameItems, 0), OFC_GROUP_OF("Include", IncItems, 0) };
static const OFC_ITEM ActItems[] = {
    { ID_SAVECLOSE, OB_BUTTON, G_SAVE, OF_LARGE, "Save &\nClose", 0, "Save & Close\nKeep it, and close the window." },
    { ID_DELETE, OB_BUTTON, G_DELETE, OF_LARGE, "Delete", 0, "Delete\nThrow it away." },
};
static const OFC_ITEM ApptOptItems[] = { { ID_ALLDAY, OB_CHECK, 0, 0, "All Day Event", 0, "All Day Event\nIt takes the whole day, with no times." } };
static const OFC_GROUP ApptGroups[] = { OFC_GROUP_OF("Actions", ActItems, 0), OFC_GROUP_OF("Options", ApptOptItems, 0) };
static const OFC_ITEM CommItems[] = { { ID_EMAIL, OB_BUTTON, G_MAIL, OF_LARGE, "E-mail", 0, "E-mail\nWrite to this contact." } };
static const OFC_GROUP ContactGroups[] = { OFC_GROUP_OF("Actions", ActItems, 0), OFC_GROUP_OF("Communicate", CommItems, 0) };
static const OFC_ITEM ManItems[] = { { ID_COMPLETE, OB_TOGGLE, G_TODO, OF_LARGE, "Mark\nComplete", 0, "Mark Complete\nThe task is done." } };
static const OFC_ITEM TagItems[] = {
    { ID_HIGH, OB_TOGGLE, G_FLAG, 0, "High Importance", 0, "High Importance" },
    { ID_LOW, OB_TOGGLE, G_DOWN, OF_ROW, "Low Importance", 0, "Low Importance" },
};
static const OFC_GROUP TaskGroups[] = { OFC_GROUP_OF("Actions", ActItems, 0), OFC_GROUP_OF("Manage Task", ManItems, 0), OFC_GROUP_OF("Tags", TagItems, 0) };
static const OFC_ITEM AcctActItems[] = { { ID_SAVECLOSE, OB_BUTTON, G_SAVE, OF_LARGE, "Save &\nClose", 0, "Save & Close" } };
static const OFC_ITEM AcctTestItems[] = {
    { ID_TEST, OB_BUTTON, G_SENDRECV, OF_LARGE, "Test Account\nSettings", 0, "Test Account Settings\nLog on to the servers, to check the settings." },
    { ID_PRESETS, OB_MENU, G_ACCOUNT, OF_LARGE, "Known\nProviders", 0, "Known Providers\nFill in the servers for a well-known mail provider." },
};
static const OFC_GROUP AcctGroups[] = { OFC_GROUP_OF("Actions", AcctActItems, 0), OFC_GROUP_OF("Settings", AcctTestItems, 0) };
static const OFC_TAB Tabs[] = {
    { "Message", MsgGroups, ARRAYSIZE(MsgGroups), ID_CTX_MAIL, NULL, 0 },
    { "Appointment", ApptGroups, ARRAYSIZE(ApptGroups), ID_CTX_APPT, NULL, 0 },
    { "Contact", ContactGroups, ARRAYSIZE(ContactGroups), ID_CTX_CONTACT, NULL, 0 },
    { "Task", TaskGroups, ARRAYSIZE(TaskGroups), ID_CTX_TASK, NULL, 0 },
    { "Account", AcctGroups, ARRAYSIZE(AcctGroups), ID_CTX_ACCOUNT, NULL, 0 },
};
static const OFC_ITEM Qat[] = { { ID_SAVEDRAFT, OB_BUTTON, G_SAVE, 0, "Save", 0, "Save (Ctrl+S)" } };

static VOID Txt(PSURFACE s, PAPXFONT f, LONG x, LONG top, PCSTR t, ULONG c) { FontDraw(s, f, x, top + f->Ascent, t, c); }
static VOID Get(ULONG i, PCHAR Out, ULONG Size) { ULONG n = i < FCount ? MIN(F[i].T.Len, Size - 1) : 0; if (n) memcpy(Out, F[i].T.Text, n); Out[n] = 0; }
static VOID Set(ULONG i, PCSTR v) { if (i < FCount) OfcTextSet(&F[i].T, v ? v : "", v ? (ULONG)strlen(v) : 0); }
static VOID TimeText(LONG Min, PCHAR Out, ULONG Size) { _snprintf(Out, Size, "%ld:%02ld %s", (Min / 60 + 11) % 12 + 1, Min % 60, Min >= 720 ? "PM" : "AM"); }
static LONG ParseTime(PCSTR s)
{
    LONG h = 0, m = 0;
    BOOLEAN any = FALSE;
    while (*s == ' ') s++;
    while (isdigit_(*s)) { h = h * 10 + (*s++ - '0'); any = TRUE; }
    if (*s == ':' || *s == '.') { s++; while (isdigit_(*s)) m = m * 10 + (*s++ - '0'); }
    while (*s == ' ') s++;
    if (!any) return -1;
    if ((*s | 32) == 'p' && h < 12) h += 12;
    if ((*s | 32) == 'a' && h == 12) h = 0;
    if (h > 23 || m > 59) return -1;
    return h * 60 + m;
}

static VOID Setup(int K, PCSTR const *Labels, ULONG N, int MultiAt)
{
    for (ULONG i = 0; i < FCount; i++) OfcTextFree(&F[i].T);
    for (ULONG i = 0; i < AttCount; i++) if (Att[i].Data) ExFreePool(Att[i].Data);
    AttCount = 0;
    Kind = K;
    FCount = N;
    for (ULONG i = 0; i < N; i++) {
        F[i].Label = Labels[i];
        F[i].Multi = (int)i == MultiAt;
        OfcTextInit(&F[i].T, NULL);
        F[i].T.SingleLine = !F[i].Multi;
        F[i].T.Password = K == IE_ACCOUNT && i == 7;
    }
    Focus = 0;
    Modified = FALSE;
    AllDay = Done = FALSE;
    Priority = 1;
    DraftFile[0] = 0;
    Status[0] = 0;
    Bar.Tab = 0;
    Bar.Backstage = FALSE;
}
static VOID Show(PCSTR T)
{
    _snprintf(Title, sizeof(Title), "%s", T);
    Win.Title = Title;
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    CaretOn = TRUE; CaretAt = ShTicks();
    ShInvalidateWindow(&Win);
}
BOOLEAN ItemIsOpen(VOID) { return Win.Open; }
static BOOLEAN Busy(VOID)
{
    if (!Win.Open) return FALSE;
    ShBringToFront(&Win);
    ShErrorBox(&Win, "Apex Mail", "Finish with the item that's open first: save it or close it.");
    return TRUE;
}

VOID ItemOpenMail(PCSTR To, PCSTR Cc, PCSTR Subject, PCSTR Body, PCWSTR Draft)
{
    if (Busy()) return;
    static PCSTR const l[] = { "To...", "Cc...", "Subject:", "" };
    Setup(IE_MAIL, l, 4, 3);
    Set(0, To); Set(1, Cc); Set(2, Subject); Set(3, Body);
    if (Draft) wcsncpy(DraftFile, Draft, 299);
    Focus = To && *To ? (Subject && *Subject ? 3 : 2) : 0;
    if (Focus == 3) F[3].T.Caret = F[3].T.Anchor = 0;
    CHAR t[220];
    _snprintf(t, sizeof(t), "%s - Message (Plain Text)", Subject && *Subject ? Subject : "Untitled");
    Show(t);
}
VOID ItemOpenAppt(int I, LONG Day, LONG Start)
{
    if (Busy()) return;
    static PCSTR const l[] = { "Subject:", "Location:", "Start date:", "Start time:", "End time:", "" };
    Setup(IE_APPT, l, 6, 5);
    Index = I;
    CHAR d[32], a[24], b[24];
    if (I >= 0 && (ULONG)I < ApptCount) {
        APPT *ap = Appts[I];
        Set(0, ap->Subject); Set(1, ap->Location); Set(5, ap->Notes);
        Day = ap->Day; Start = ap->Start;
        AllDay = ap->AllDay;
        TimeText(ap->End, b, sizeof(b));
    } else TimeText(MIN(Start + 30, 1439), b, sizeof(b));
    OfcDateText(Day, d, sizeof(d));
    TimeText(Start, a, sizeof(a));
    Set(2, d); Set(3, a); Set(4, b);
    Show(I >= 0 ? "Appointment" : "Untitled - Appointment");
}
VOID ItemOpenContact(int I)
{
    if (Busy()) return;
    static PCSTR const l[] = { "Full Name...", "Company:", "Job title:", "E-mail...", "Business phone:", "Mobile phone:", "Address:", "" };
    Setup(IE_CONTACT, l, 8, 7);
    Index = I;
    if (I >= 0 && (ULONG)I < ContactCount) {
        CONTACT *c = Contacts[I];
        Set(0, c->Name); Set(1, c->Company); Set(2, c->Title); Set(3, c->Email); Set(4, c->Phone); Set(5, c->Mobile); Set(6, c->Address); Set(7, c->Notes);
    }
    CHAR t[120];
    _snprintf(t, sizeof(t), "%s - Contact", I >= 0 ? Contacts[I]->Name : "Untitled");
    Show(t);
}
VOID ItemOpenTask(int I)
{
    if (Busy()) return;
    static PCSTR const l[] = { "Subject:", "Due date:", "" };
    Setup(IE_TASK, l, 3, 2);
    Index = I;
    if (I >= 0 && (ULONG)I < TaskCount) {
        TASK *t = Tasks[I];
        CHAR d[32];
        if (t->Due) OfcDateText(t->Due, d, sizeof(d)); else strcpy(d, "None");
        Set(0, t->Subject); Set(1, d); Set(2, t->Notes);
        Done = t->Done; Priority = t->Priority;
    } else Set(1, "None");
    CHAR t[220];
    _snprintf(t, sizeof(t), "%s - Task", I >= 0 ? Tasks[I]->Subject : "Untitled");
    Show(t);
}
VOID ItemOpenAccount(VOID)
{
    if (Busy()) return;
    static PCSTR const l[] = { "Your Name:", "E-mail Address:", "Incoming mail server (IMAP):", "Port:", "Outgoing mail server (SMTP):", "Port:", "User Name:", "Password:" };
    Setup(IE_ACCOUNT, l, 8, -1);
    CHAR p[8];
    Set(0, Acct.Name); Set(1, Acct.Email); Set(2, Acct.ImapHost); _snprintf(p, sizeof(p), "%u", Acct.ImapPort); Set(3, p);
    Set(4, Acct.SmtpHost); _snprintf(p, sizeof(p), "%u", Acct.SmtpPort); Set(5, p); Set(6, Acct.User); Set(7, Acct.Password);
    Show("Account Settings");
}

/* ------------------------------------------------------------ geometry */
static RECT Content(VOID) { return OfcContentRect(&Bar, ShClientRect(&Win)); }
static LONG LabelW(VOID) { return Kind == IE_ACCOUNT ? 200 : Kind == IE_MAIL ? 76 : 120; }
static RECT FieldRect(ULONG i)
{
    RECT c = Content();
    if (F[i].Multi) return (RECT){ c.left + 10, BodyTop, c.right - 10, c.bottom - 10 };
    LONG x = c.left + 14 + (Kind == IE_MAIL ? 80 : 0) + LabelW();
    LONG w = Kind == IE_MAIL ? c.right - 12 - x : MIN(Kind == IE_ACCOUNT && (i == 3 || i == 5) ? 70 : 380, c.right - 12 - x);
    return MakeRect(x, c.top + 12 + (LONG)i * 32, w, 24);
}
static RECT LabelRect(ULONG i) { RECT f = FieldRect(i); return MakeRect(f.left - LabelW() - 4, f.top, LabelW(), 24); }
static RECT SendRect(VOID) { RECT c = Content(); return MakeRect(c.left + 12, c.top + 12, 70, 56); }
static RECT AttRect(ULONG i)
{
    RECT f = FieldRect(2);
    LONG x = f.left;
    for (ULONG k = 0; k < i; k++) x += MIN(220, FontMeasure(Apxw.FontUi, Att[k].Name) + 74) + 6;
    return MakeRect(x, f.bottom + 8, MIN(220, FontMeasure(Apxw.FontUi, Att[i].Name) + 74), 22);
}
static VOID Layout(VOID)
{
    ULONG singles = 0;
    for (ULONG i = 0; i < FCount; i++) if (!F[i].Multi) singles++;
    RECT c = Content();
    BodyTop = c.top + 12 + (LONG)singles * 32 + 8;
    if (Kind == IE_MAIL && AttCount) BodyTop += 30;
    if (Kind == IE_APPT || Kind == IE_TASK) BodyTop += 34;
}

/* ------------------------------------------------------------ painting */
static VOID CheckBox(PSURFACE s, LONG x, LONG y, BOOLEAN On, BOOLEAN Hot)
{
    RECT b = MakeRect(x, y, 14, 14);
    GdiFillRect(s, b, Hot ? RGB(255, 245, 210) : RGB(255, 255, 255));
    GdiRoundFrame(s, b, 0, RGB(110, 120, 140));
    if (On) for (int q = 0; q < 7; q++) GdiFillRect(s, MakeRect(b.left + 2 + q, b.top + (q < 3 ? 5 + q : 10 - q), 2, 2), RGB(30, 60, 120));
}
static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    RECT cc = OfcContentRect(&Bar, c), clip = s->Clip, x;
    Layout();
    if (IntersectRect(&x, &clip, &cc)) {
        GdiSetClip(s, &x);
        GdiFillRect(s, cc, RGB(241, 245, 251));
        if (Kind == IE_MAIL) {
            RECT sr = SendRect();
            BOOLEAN hot = w->Hot == EL_SEND;
            GdiRoundRect(s, sr, 3, hot ? RGB(255, 240, 200) : RGB(250, 252, 255), hot ? RGB(255, 214, 120) : RGB(222, 232, 246));
            GdiRoundFrame(s, sr, 3, hot ? RGB(229, 195, 101) : RGB(150, 170, 200));
            OfcGlyphLarge(s, MakeRect(sr.left, sr.top + 2, sr.right - sr.left, 34), G_MAIL);
            RECT lt = { sr.left, sr.top + 34, sr.right, sr.bottom - 2 };
            LONG tw = FontMeasure(Apxw.FontUi, "Send");
            Txt(s, Apxw.FontUi, lt.left + (lt.right - lt.left - tw) / 2, lt.top + 2, "Send", RGB(20, 20, 20));
        }
        for (ULONG i = 0; i < FCount; i++) {
            RECT f = FieldRect(i);
            if (!F[i].Multi) {
                RECT l = LabelRect(i);
                BOOLEAN button = Kind == IE_MAIL && i < 2;
                if (button) {
                    BOOLEAN hot = w->Hot == EL_TO + (int)i;
                    GdiRoundRect(s, l, 2, hot ? RGB(255, 240, 200) : RGB(250, 252, 255), hot ? RGB(255, 214, 120) : RGB(222, 232, 246));
                    GdiRoundFrame(s, l, 2, RGB(150, 170, 200));
                    LONG tw = FontMeasure(Apxw.FontUi, F[i].Label);
                    Txt(s, Apxw.FontUi, l.left + (l.right - l.left - tw) / 2, l.top + 4, F[i].Label, RGB(20, 20, 20));
                } else Txt(s, Apxw.FontUi, l.left, l.top + 4, F[i].Label, RGB(30, 40, 60));
            }
            GdiFillRect(s, f, RGB(255, 255, 255));
            GdiRoundFrame(s, f, 0, (int)i == Focus ? RGB(229, 195, 101) : w->Hot == EL_FIELD + (int)i ? RGB(200, 180, 120) : RGB(171, 182, 200));
            F[i].T.Font = OfcFont(DF_BODY, F[i].Multi ? 11 : 10, FALSE, FALSE);
            F[i].T.Color = RGB(0, 0, 0);
            RECT tr = F[i].Multi ? (RECT){ f.left + 8, f.top + 6, f.right - 6, f.bottom - 4 } : (RECT){ f.left + 5, f.top + 3, f.right - 4, f.bottom - 2 };
            OfcTextPaint(&F[i].T, s, tr, (int)i == Focus, CaretOn);
        }
        if (Kind == IE_MAIL) for (ULONG i = 0; i < AttCount; i++) {
            RECT a = AttRect(i);
            GdiRoundRect(s, a, 3, RGB(255, 255, 255), RGB(240, 243, 248));
            GdiRoundFrame(s, a, 3, RGB(170, 182, 200));
            OfcGlyph(s, MakeRect(a.left + 3, a.top, 18, a.bottom - a.top), G_ATTACH, RGB(80, 90, 110));
            CHAR n[200];
            _snprintf(n, sizeof(n), "%s (%lu KB)", Att[i].Name, (Att[i].Len + 1023) / 1024);
            RECT tr = { a.left + 22, a.top, a.right - 18, a.bottom }, tc;
            IntersectRect(&tc, &tr, &x);
            GdiSetClip(s, &tc);
            Txt(s, Apxw.FontUi, tr.left, a.top + 3, n, RGB(20, 20, 20));
            GdiSetClip(s, &x);
            ULONG ink = w->Hot == EL_ATT + (int)i ? RGB(200, 40, 30) : RGB(110, 116, 126);
            for (int q = 0; q < 7; q++) { GdiFillRect(s, MakeRect(a.right - 14 + q, a.top + 7 + q, 2, 1), ink); GdiFillRect(s, MakeRect(a.right - 8 - q, a.top + 7 + q, 2, 1), ink); }
        }
        if (Kind == IE_APPT || Kind == IE_TASK) {
            LONG y = BodyTop - 36;
            RECT l0 = LabelRect(0);
            if (Kind == IE_APPT) { CheckBox(s, l0.left, y + 5, AllDay, w->Hot == EL_ALLDAY); Txt(s, Apxw.FontUi, l0.left + 22, y + 4, "All day event", RGB(30, 40, 60)); }
            else {
                CheckBox(s, l0.left, y + 5, Done, w->Hot == EL_DONE);
                Txt(s, Apxw.FontUi, l0.left + 22, y + 4, "Completed", RGB(30, 40, 60));
                static const PCSTR pri[3] = { "Low", "Normal", "High" };
                CHAR p[40];
                _snprintf(p, sizeof(p), "Priority: %s", pri[MIN(Priority, 2)]);
                Txt(s, Apxw.FontUi, l0.left + 160, y + 4, p, Priority == 2 ? RGB(200, 30, 30) : RGB(30, 40, 60));
            }
        }
        if (Kind == IE_ACCOUNT) {
            RECT c2 = Content();
            LONG y = c2.top + 12 + 8 * 32 + 10;
            static const PCSTR help[] = {
                "Apex Mail gets your mail with IMAP and sends it with SMTP. Ports 993 (IMAP) and 465 (SMTP) use TLS, so",
                "your password and mail are private on the way; other ports are plain connections, for servers on your own network.",
                "Many providers want an app password here rather than your usual one: look for \"app passwords\" in your",
                "provider's security settings. Known Providers fills in the servers for some of them.",
                "Mail to the people who use this computer goes straight to them, with or without an account.",
            };
            for (ULONG i = 0; i < ARRAYSIZE(help); i++) Txt(s, Apxw.FontSmall, c2.left + 18, y + (LONG)i * 17, help[i], RGB(80, 90, 110));
        }
        GdiSetClip(s, &clip);
    }
    OfcPaintChrome(w, s, c, &Bar, Status[0] ? Status : NetBusy ? NetStatus : "", "");
    OfcOverlaysPaint(s, w->Hot);
}

/* ------------------------------------------------------------ saving and sending */
static VOID Close(VOID) { Modified = FALSE; ShCloseWindow(&Win); MainChanged(); }
static BOOLEAN ResolveNames(VOID)
{
    /* names in To and Cc without an @: a contact's, or someone on this computer */
    for (ULONG f = 0; f < 2; f++) {
        CHAR list[24][160], out[2000] = "", v[2000];
        Get(f, v, sizeof(v));
        ULONG n = SplitAddresses(v, list, 24);
        for (ULONG i = 0; i < n; i++) {
            CHAR one[200];
            _snprintf(one, sizeof(one), "%s", list[i]);
            if (!strchr(one, '@')) {
                BOOLEAN found = FALSE;
                for (ULONG k = 0; k < ContactCount && !found; k++)
                    if (Contacts[k]->Email[0] && (!OfcStrICmp(Contacts[k]->Name, one) || OfcStrIStr(Contacts[k]->Name, one) == Contacts[k]->Name)) { _snprintf(one, sizeof(one), "%s <%s>", Contacts[k]->Name, Contacts[k]->Email); found = TRUE; }
                if (!found && !IsLocalAddress(one, NULL, 0)) {
                    CHAR m[300];
                    _snprintf(m, sizeof(m), "Apex Mail does not recognize \"%s\". Type an e-mail address, a contact's name, or the name of an account on this computer.", one);
                    ShErrorBox(&Win, "Apex Mail", m);
                    Focus = (int)f;
                    return FALSE;
                }
            }
            ULONG l = (ULONG)strlen(out);
            _snprintf(out + l, sizeof(out) - l, "%s%s", l ? "; " : "", one);
        }
        Set(f, out);
    }
    return TRUE;
}
static VOID BuildCurrent(OFC_BUF *b)
{
    CHAR me[200], to[2000], cc[2000], subj[300];
    MyAddress(me, sizeof(me));
    Get(0, to, sizeof(to)); Get(1, cc, sizeof(cc)); Get(2, subj, sizeof(subj));
    PCHAR body = OfcStrDupN(F[3].T.Text ? F[3].T.Text : "", F[3].T.Len);
    BuildMessage(b, me, to, cc, subj, body ? body : "", Att, AttCount, NULL);
    if (body) ExFreePool(body);
}
static VOID DropDraft(VOID) { if (DraftFile[0]) OfcDeleteFile(DraftFile); DraftFile[0] = 0; }
static VOID SaveDraft(VOID)
{
    OFC_BUF b = { 0 };
    BuildCurrent(&b);
    WCHAR dir[260], name[48];
    FolderPath(F_DRAFTS, dir, ARRAYSIZE(dir));
    DropDraft();
    if (b.Data && StoreMessage(dir, b.Data, b.Len, name, TRUE)) { ShJoinPath(DraftFile, ARRAYSIZE(DraftFile), dir, name); Modified = FALSE; _snprintf(Status, sizeof(Status), "Saved to Drafts."); }
    OfcBufFree(&b);
    MainChanged();
}
static VOID Send(VOID)
{
    CHAR to[2000], cc[2000];
    Get(0, to, sizeof(to)); Get(1, cc, sizeof(cc));
    if (!to[0] && !cc[0]) { ShErrorBox(&Win, "Apex Mail", "There must be at least one name or contact group in the To or Cc box."); Focus = 0; return; }
    if (!ResolveNames()) return;
    Get(0, to, sizeof(to)); Get(1, cc, sizeof(cc));
    OFC_BUF b = { 0 };
    BuildCurrent(&b);
    if (!b.Data) return;
    CHAR list[48][160], all[4100];
    _snprintf(all, sizeof(all), "%s; %s", to, cc);
    ULONG n = SplitAddresses(all, list, 48);
    BOOLEAN allLocal = TRUE;
    for (ULONG i = 0; i < n; i++) if (!IsLocalAddress(list[i], NULL, 0)) allLocal = FALSE;
    WCHAR dir[260];
    if (allLocal) {
        /* once to each mailbox, however many ways it was named */
        static WCHAR done[48][260];
        ULONG nd = 0;
        for (ULONG i = 0; i < n; i++) {
            WCHAR box[260];
            if (!IsLocalAddress(list[i], box, ARRAYSIZE(box))) continue;
            BOOLEAN dup = FALSE;
            for (ULONG k = 0; k < nd; k++) if (!_wcsicmp(done[k], box)) dup = TRUE;
            if (dup) continue;
            if (nd < 48) wcscpy(done[nd++], box);
            DeliverLocal(list[i], b.Data, b.Len);
        }
        FolderPath(F_SENT, dir, ARRAYSIZE(dir));
        StoreMessage(dir, b.Data, b.Len, NULL, TRUE);
    } else {
        FolderPath(F_OUTBOX, dir, ARRAYSIZE(dir));
        StoreMessage(dir, b.Data, b.Len, NULL, TRUE);
        if (AcctConfigured()) NetStart(TRUE, FALSE, FALSE);
    }
    OfcBufFree(&b);
    DropDraft();
    Close();
}
static BOOLEAN SaveItem(VOID)
{
    CHAR v[2000];
    if (Kind == IE_APPT) {
        CHAR d[40], a[24], e[24];
        Get(2, d, sizeof(d)); Get(3, a, sizeof(a)); Get(4, e, sizeof(e));
        LONG day = OfcParseDate(d), st = ParseTime(a), en = ParseTime(e);
        if (!day) { ShErrorBox(&Win, "Apex Mail", "The start date isn't a date. Type it like 11/11/2026."); Focus = 2; return FALSE; }
        if (!AllDay && (st < 0 || en < 0)) { ShErrorBox(&Win, "Apex Mail", "The times aren't times. Type them like 9:30 AM or 14:00."); Focus = st < 0 ? 3 : 4; return FALSE; }
        if (!AllDay && en < st) { ShErrorBox(&Win, "Apex Mail", "The end time you entered occurs before the start time."); Focus = 4; return FALSE; }
        APPT *ap = Index >= 0 ? Appts[Index] : ApptCount < MAX_ITEMS ? OfcAlloc(sizeof(APPT)) : NULL;
        if (!ap) return FALSE;
        Get(0, v, sizeof(v)); _snprintf(ap->Subject, sizeof(ap->Subject), "%s", v[0] ? v : "(No subject)");
        Get(1, v, sizeof(v)); _snprintf(ap->Location, sizeof(ap->Location), "%s", v);
        ap->Day = day; ap->Start = AllDay ? 0 : st; ap->End = AllDay ? 1440 : en; ap->AllDay = AllDay;
        if (ap->Notes) ExFreePool(ap->Notes);
        ap->Notes = OfcStrDupN(F[5].T.Text ? F[5].T.Text : "", F[5].T.Len);
        if (Index < 0) Appts[ApptCount++] = ap;
    } else if (Kind == IE_CONTACT) {
        Get(0, v, sizeof(v));
        CHAR em[200];
        Get(3, em, sizeof(em));
        if (!v[0] && !em[0]) { ShErrorBox(&Win, "Apex Mail", "Give the contact a name or an e-mail address."); Focus = 0; return FALSE; }
        CONTACT *c = Index >= 0 ? Contacts[Index] : ContactCount < MAX_ITEMS ? OfcAlloc(sizeof(CONTACT)) : NULL;
        if (!c) return FALSE;
        Get(0, c->Name, sizeof(c->Name)); Get(1, c->Company, sizeof(c->Company)); Get(2, c->Title, sizeof(c->Title)); Get(3, c->Email, sizeof(c->Email));
        Get(4, c->Phone, sizeof(c->Phone)); Get(5, c->Mobile, sizeof(c->Mobile)); Get(6, c->Address, sizeof(c->Address));
        if (c->Notes) ExFreePool(c->Notes);
        c->Notes = OfcStrDupN(F[7].T.Text ? F[7].T.Text : "", F[7].T.Len);
        if (Index < 0) {
            /* in order of name */
            ULONG at = 0;
            while (at < ContactCount && OfcStrICmp(Contacts[at]->Name, c->Name) < 0) at++;
            memmove(&Contacts[at + 1], &Contacts[at], sizeof(PVOID) * (ContactCount - at));
            Contacts[at] = c;
            ContactCount++;
        }
    } else if (Kind == IE_TASK) {
        Get(0, v, sizeof(v));
        if (!v[0]) { ShErrorBox(&Win, "Apex Mail", "Give the task a subject."); Focus = 0; return FALSE; }
        CHAR d[40];
        Get(1, d, sizeof(d));
        LONG due = OfcParseDate(d);
        if (!due && d[0] && OfcStrICmp(d, "none")) { ShErrorBox(&Win, "Apex Mail", "The due date isn't a date. Type it like 11/20/2026, or None."); Focus = 1; return FALSE; }
        TASK *t = Index >= 0 ? Tasks[Index] : TaskCount < MAX_ITEMS ? OfcAlloc(sizeof(TASK)) : NULL;
        if (!t) return FALSE;
        _snprintf(t->Subject, sizeof(t->Subject), "%s", v);
        t->Due = due; t->Done = Done; t->Priority = Priority;
        if (t->Notes) ExFreePool(t->Notes);
        t->Notes = OfcStrDupN(F[2].T.Text ? F[2].T.Text : "", F[2].T.Len);
        if (Index < 0) Tasks[TaskCount++] = t;
    } else if (Kind == IE_ACCOUNT) {
        CHAR p1[8], p2[8];
        Get(0, Acct.Name, sizeof(Acct.Name)); Get(1, Acct.Email, sizeof(Acct.Email)); Get(2, Acct.ImapHost, sizeof(Acct.ImapHost)); Get(3, p1, sizeof(p1));
        Get(4, Acct.SmtpHost, sizeof(Acct.SmtpHost)); Get(5, p2, sizeof(p2)); Get(6, Acct.User, sizeof(Acct.User)); Get(7, Acct.Password, sizeof(Acct.Password));
        ULONG a = 0, b = 0;
        for (PCHAR q = p1; isdigit_(*q); q++) a = a * 10 + (ULONG)(*q - '0');
        for (PCHAR q = p2; isdigit_(*q); q++) b = b * 10 + (ULONG)(*q - '0');
        Acct.ImapPort = (USHORT)(a && a < 65536 ? a : 993);
        Acct.SmtpPort = (USHORT)(b && b < 65536 ? b : 465);
        if (Acct.Email[0] && !strchr(Acct.Email, '@')) { ShErrorBox(&Win, "Apex Mail", "The e-mail address needs an @, like you@example.com."); Focus = 1; return FALSE; }
        if (!AcctSave() && StoreOk) ShErrorBox(&Win, "Apex Mail", "The account settings couldn't be saved.");
        return TRUE;
    }
    ItemsSave();
    return TRUE;
}
static VOID DeleteItem(VOID)
{
    if (Index < 0) { Close(); return; }
    if (Kind == IE_APPT && (ULONG)Index < ApptCount) { if (Appts[Index]->Notes) ExFreePool(Appts[Index]->Notes); ExFreePool(Appts[Index]); memmove(&Appts[Index], &Appts[Index + 1], sizeof(PVOID) * (ApptCount - Index - 1)); ApptCount--; }
    else if (Kind == IE_CONTACT && (ULONG)Index < ContactCount) { if (Contacts[Index]->Notes) ExFreePool(Contacts[Index]->Notes); ExFreePool(Contacts[Index]); memmove(&Contacts[Index], &Contacts[Index + 1], sizeof(PVOID) * (ContactCount - Index - 1)); ContactCount--; }
    else if (Kind == IE_TASK && (ULONG)Index < TaskCount) { if (Tasks[Index]->Notes) ExFreePool(Tasks[Index]->Notes); ExFreePool(Tasks[Index]); memmove(&Tasks[Index], &Tasks[Index + 1], sizeof(PVOID) * (TaskCount - Index - 1)); TaskCount--; }
    ItemsSave();
    Close();
}
static VOID AttachDone(PVOID Ctx, PCWSTR File)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!File || AttCount >= ARRAYSIZE(Att)) return;
    PVOID d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(File, &d, &n))) { ShErrorBox(&Win, "Apex Mail", "That file couldn't be read."); return; }
    if (n > 20 * 1024 * 1024) { ExFreePool(d); ShErrorBox(&Win, "Apex Mail", "The file you're attaching is bigger than the server allows (20 MB)."); return; }
    Att[AttCount].Data = d;
    Att[AttCount].Len = n;
    OfcLeafUtf8(File, Att[AttCount].Name, sizeof(Att[0].Name));
    AttCount++;
    Modified = TRUE;
    ShInvalidateWindow(&Win);
}
static VOID AskDone(int Choice)
{
    if (Choice == 2) return;
    if (Choice == 0) { if (Kind == IE_MAIL) SaveDraft(); else if (!SaveItem()) return; }
    Close();
}

static VOID GetState(int Id, OFC_STATE *s)
{
    switch (Id) {
    case ID_CTX_MAIL: s->Checked = Kind == IE_MAIL; break;
    case ID_CTX_APPT: s->Checked = Kind == IE_APPT; break;
    case ID_CTX_CONTACT: s->Checked = Kind == IE_CONTACT; break;
    case ID_CTX_TASK: s->Checked = Kind == IE_TASK; break;
    case ID_CTX_ACCOUNT: s->Checked = Kind == IE_ACCOUNT; break;
    case ID_ALLDAY: s->Checked = AllDay; break;
    case ID_COMPLETE: s->Checked = Done; break;
    case ID_HIGH: s->Checked = Priority == 2; break;
    case ID_LOW: s->Checked = Priority == 0; break;
    case ID_TEST: s->Disabled = NetBusy != 0; break;
    case ID_DELETE: s->Disabled = Index < 0; break;
    }
}
static CHAR InfoBuf[300];
static PCSTR Info(VOID)
{
    static const PCSTR kinds[] = { "Message", "Appointment", "Contact", "Task", "Account" };
    _snprintf(InfoBuf, sizeof(InfoBuf), "Item\t%s\nStatus\t%s", kinds[Kind], Modified ? "Changed, not saved yet" : "Saved");
    return InfoBuf;
}
static OFC_BAR Bar = { &App, Tabs, ARRAYSIZE(Tabs), GetState, NULL, Qat, ARRAYSIZE(Qat), NULL, Info };

static VOID Execute(OFC_COMMAND *c)
{
    RECT r = c->Anchor;
    if (c->Kind == OFC_CMD_CLOSE) { ShRequestClose(&Win); return; }
    if (c->Kind != OFC_CMD_ITEM) return;
    Status[0] = 0;
    OFC_TEXT *t = Focus >= 0 && (ULONG)Focus < FCount ? &F[Focus].T : NULL;
    switch (c->Id) {
    case ID_SAVECLOSE: if (SaveItem()) Close(); return;
    case ID_DELETE: DeleteItem(); return;
    case ID_SAVEDRAFT: if (Kind == IE_MAIL) SaveDraft(); else if (SaveItem()) { Modified = FALSE; _snprintf(Status, sizeof(Status), "Saved."); MainChanged(); } break;
    case ID_PASTE: if (t) { ULONG n; PCSTR p = ShGetClipboardText(&n); if (p) { OfcTextInsert(t, p, n); Modified = TRUE; } } break;
    case ID_COPY: case ID_CUT: if (t) { OfcTextCopy(t); if (c->Id == ID_CUT) { OfcTextInsert(t, "", 0); Modified = TRUE; } } break;
    case ID_ADDRBOOK: {
        static PCSTR names[40];
        static CHAR buf[40][120];
        ULONG n = 0;
        for (ULONG i = 0; i < ContactCount && n < 40; i++) if (Contacts[i]->Email[0]) { _snprintf(buf[n], 120, "%s <%s>", Contacts[i]->Name, Contacts[i]->Email); names[n] = buf[n]; n++; }
        for (ULONG i = 0; i < ShAccountCount && n < 40; i++) { _snprintf(buf[n], 120, "%s (on this computer)", ShAccounts[i].Name); names[n] = buf[n]; n++; }
        if (!n) { ShErrorBox(&Win, "Apex Mail", "Your Contacts have no e-mail addresses yet. Add some in Contacts."); break; }
        OfcMenu(&Win, r.left, r.bottom, names, n, M_ADDR, -1);
        break;
    }
    case ID_CHECKNAMES: if (ResolveNames()) _snprintf(Status, sizeof(Status), "All the names are recognized."); break;
    case ID_ATTACH: { WCHAR f[260]; OfcDocumentsFolder(f, ARRAYSIZE(f)); ShFileDialogEx(&Win, FALSE, "Insert File", f, NULL, NULL, "Any file", AttachDone, NULL); break; }
    case ID_ALLDAY: AllDay = !AllDay; Modified = TRUE; break;
    case ID_COMPLETE: Done = !Done; Modified = TRUE; break;
    case ID_HIGH: Priority = Priority == 2 ? 1 : 2; Modified = TRUE; break;
    case ID_LOW: Priority = Priority == 0 ? 1 : 0; Modified = TRUE; break;
    case ID_EMAIL: {
        CHAR name[100], em[200], to[320];
        Get(0, name, sizeof(name)); Get(3, em, sizeof(em));
        if (!em[0]) { ShErrorBox(&Win, "Apex Mail", "This contact has no e-mail address."); break; }
        _snprintf(to, sizeof(to), "%s <%s>", name, em);
        if (Modified && !SaveItem()) break;
        Close();
        ItemOpenMail(to, "", "", "", NULL);
        return;
    }
    case ID_TEST: {
        ACCOUNT keep = Acct;
        if (!SaveItem()) break;
        if (!AcctConfigured()) { Acct = keep; ShErrorBox(&Win, "Apex Mail", "Fill in your e-mail address and at least one server first."); break; }
        NetStart(TRUE, TRUE, TRUE);
        _snprintf(Status, sizeof(Status), "Testing the account settings...");
        break;
    }
    case ID_PRESETS: { static PCSTR const m[] = { "Gmail", "Yahoo Mail", "Fastmail", "AOL Mail", "GMX Mail" }; OfcMenu(&Win, r.left, r.bottom, m, 5, M_PRESET, -1); break; }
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
    Layout();
    if (Kind == IE_MAIL) {
        RECT sr = SendRect();
        if (PtInRect(&sr, x, y)) return EL_SEND;
        for (ULONG i = 0; i < 2; i++) { RECT l = LabelRect(i); if (PtInRect(&l, x, y)) return EL_TO + (int)i; }
        for (ULONG i = 0; i < AttCount; i++) { RECT a = AttRect(i); if (PtInRect(&a, x, y)) return EL_ATT + (int)i; }
    }
    if (Kind == IE_APPT || Kind == IE_TASK) {
        RECT l0 = LabelRect(0);
        LONG yy = BodyTop - 36;
        if (y >= yy && y < yy + 24 && x >= l0.left && x < l0.left + 120) return Kind == IE_APPT ? EL_ALLDAY : EL_DONE;
        if (Kind == IE_TASK && y >= yy && y < yy + 24 && x >= l0.left + 160 && x < l0.left + 300) return EL_HIGH;
    }
    for (ULONG i = 0; i < FCount; i++) { RECT f = FieldRect(i); if (PtInRect(&f, x, y)) return EL_FIELD + (int)i; }
    return 0;
}
static RECT TextArea(ULONG i) { RECT f = FieldRect(i); return F[i].Multi ? (RECT){ f.left + 8, f.top + 6, f.right - 6, f.bottom - 4 } : (RECT){ f.left + 5, f.top + 3, f.right - 4, f.bottom - 2 }; }
static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    RECT c = ShClientRect(w);
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); return; }
    if (id >= EL_FIELD && id < EL_FIELD + MAXF) {
        Focus = id - EL_FIELD;
        OfcTextClick(&F[Focus].T, TextArea((ULONG)Focus), x, y, (ShModifiers() & SH_MOD_SHIFT) != 0, Dbl);
        CaretOn = TRUE; CaretAt = ShTicks();
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_SEND) { Send(); return; }
    if (id == EL_TO || id == EL_CC) { OFC_COMMAND cmd = { OFC_CMD_ITEM, ID_ADDRBOOK, -1 }; cmd.Anchor = LabelRect((ULONG)(id - EL_TO)); Focus = id - EL_TO; Execute(&cmd); return; }
    if (id >= EL_ATT && id < EL_ATT + 16) {
        ULONG i = (ULONG)(id - EL_ATT);
        RECT a = AttRect(i);
        if (x >= a.right - 18) { if (Att[i].Data) ExFreePool(Att[i].Data); memmove(&Att[i], &Att[i + 1], sizeof(ATTACH) * (AttCount - i - 1)); AttCount--; Modified = TRUE; }
        ShInvalidateWindow(w);
        return;
    }
    if (id == EL_ALLDAY) { AllDay = !AllDay; Modified = TRUE; ShInvalidateWindow(w); return; }
    if (id == EL_DONE) { Done = !Done; Modified = TRUE; ShInvalidateWindow(w); return; }
    if (id == EL_HIGH) { Priority = (UCHAR)((Priority + 1) % 3); Modified = TRUE; ShInvalidateWindow(w); return; }
    if (id > 0) {
        OFC_COMMAND cmd;
        if (OfcClick(&Bar, w, c, id, Dbl, &cmd)) Execute(&cmd);
    }
    ShInvalidateWindow(w);
}
static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id < EL_FIELD || id >= EL_FIELD + MAXF || Phase == DRAG_BEGIN) return;
    ULONG i = (ULONG)(id - EL_FIELD);
    if (i < FCount && (int)i == Focus) { OfcTextDrag(&F[i].T, TextArea(i), x, y); ShInvalidateWindow(w); }
}
static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (OfcKey(&Bar, w, k)) return;
    if (OfcOverlayOpen()) { OfcOverlaysClose(w); if (k->Code == 0x01) return; }
    OFC_COMMAND c = { OFC_CMD_ITEM, 0, -1 };
    if (k->Ctrl && k->Code == 0x1F) { c.Id = ID_SAVEDRAFT; Execute(&c); return; }
    if (k->Ctrl && k->Code == 0x25 && Kind == IE_MAIL) { c.Id = ID_CHECKNAMES; Execute(&c); return; }
    if ((k->Ctrl && k->Ch == '\n') || (k->Alt && k->Code == 0x1F && Kind == IE_MAIL)) { if (Kind == IE_MAIL) Send(); else { c.Id = ID_SAVECLOSE; Execute(&c); } return; }
    if (k->Code == 0x01) { ShRequestClose(w); return; }
    if (Focus < 0 || (ULONG)Focus >= FCount) return;
    if ((k->Ch == '\t' || k->Code == 0x0F) && !F[Focus].Multi) { Focus = k->Shift ? (Focus ? Focus - 1 : (int)FCount - 1) : (Focus + 1) % (int)FCount; OfcTextSelectAll(&F[Focus].T); ShInvalidateWindow(w); return; }
    if (k->Ch == '\n' && !F[Focus].Multi) { Focus = (Focus + 1) % (int)FCount; ShInvalidateWindow(w); return; }
    OfcTextKey(&F[Focus].T, k);
    if (OfcTextChanged(&F[Focus].T)) Modified = TRUE;
    CaretOn = TRUE; CaretAt = ShTicks();
    ShInvalidateWindow(w);
}
static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    for (ULONG i = 0; i < FCount; i++) if (F[i].Multi) F[i].T.ScrollY = MAX(0, F[i].T.ScrollY - Delta * 60);
    ShInvalidateWindow(w);
}
static VOID MenuCommand(PSHWINDOW w, int Cmd)
{
    if (Cmd >= M_ADDR && Cmd < M_ADDR + 40) {
        ULONG n = 0, pick = (ULONG)(Cmd - M_ADDR);
        CHAR add[200] = "";
        for (ULONG i = 0; i < ContactCount && !add[0]; i++) if (Contacts[i]->Email[0]) { if (n == pick) _snprintf(add, sizeof(add), "%s <%s>", Contacts[i]->Name, Contacts[i]->Email); n++; }
        for (ULONG i = 0; i < ShAccountCount && !add[0]; i++) { if (n == pick) _snprintf(add, sizeof(add), "%s", ShAccounts[i].Name); n++; }
        int f = Focus == 1 ? 1 : 0;
        CHAR cur[2000];
        Get((ULONG)f, cur, sizeof(cur));
        ULONG l = (ULONG)strlen(cur);
        while (l && (cur[l - 1] == ' ' || cur[l - 1] == ';' || cur[l - 1] == ',')) cur[--l] = 0;
        _snprintf(cur + l, sizeof(cur) - l, "%s%s", l ? "; " : "", add);
        Set((ULONG)f, cur);
        Modified = TRUE;
    } else if (Cmd >= M_PRESET && Cmd < M_PRESET + 5) {
        static const struct { PCSTR Imap, Smtp; } p[5] = {
            { "imap.gmail.com", "smtp.gmail.com" }, { "imap.mail.yahoo.com", "smtp.mail.yahoo.com" }, { "imap.fastmail.com", "smtp.fastmail.com" },
            { "imap.aol.com", "smtp.aol.com" }, { "imap.gmx.com", "mail.gmx.com" },
        };
        int k = Cmd - M_PRESET;
        Set(2, p[k].Imap); Set(3, "993"); Set(4, p[k].Smtp); Set(5, "465");
        CHAR em[200];
        Get(1, em, sizeof(em));
        if (em[0]) Set(6, em);
        Modified = TRUE;
    }
    ShInvalidateWindow(w);
}
static VOID Tick(PSHWINDOW w)
{
    OfcTick(&Bar, w);
    if (ShIsActive(w) && ShTicks() - CaretAt > 530) { CaretAt = ShTicks(); CaretOn = !CaretOn; ShInvalidateWindow(w); }
    if (NetDone && NetTesting) {
        NetTesting = FALSE;
        /* the test's answer (the main window shows it too) */
        _snprintf(Status, sizeof(Status), "%s", NetStatus);
        BOOLEAN good = strstr(NetStatus, "accepted") != NULL && !strstr(NetStatus, "error");
        if (good) { static PCSTR const ok[] = { "Close" }; ShMessageBox(w, "Test Account Settings", "Congratulations! All tests completed successfully.", MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL); }
        else ShErrorBox(w, "Test Account Settings", NetStatus);
        ShInvalidateWindow(w);
        NetDone = 0;
        MainChanged();
    }
}
static BOOLEAN QueryClose(PSHWINDOW w)
{
    if (!Modified) { MainChanged(); return TRUE; }
    static const PCSTR kinds[] = { "this message", "this appointment", "this contact", "this task", "the account settings" };
    OfcAskSave(w, "Apex Mail", kinds[Kind], AskDone);
    return FALSE;
}

VOID ItemInit(PAPEX_PROGRAM_ARGS Args)
{
    UNREFERENCED_PARAMETER(Args);
    Win.Icon = MainWin.Icon;
    RECT wa = ShWorkArea();
    LONG ww = MIN(800, wa.right - wa.left - 40), wh = MIN(600, wa.bottom - wa.top - 40);
    Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2 + 30, wa.top + 40, ww, wh);
    Win.MinW = 560;
    Win.MinH = 400;
    Win.Paint = Paint;
    Win.HitTest = HitTest;
    Win.Click = Click;
    Win.Drag = Drag;
    Win.Key = Key;
    Win.Wheel = Wheel;
    Win.Tick = Tick;
    Win.MenuCommand = MenuCommand;
    Win.QueryClose = QueryClose;
    Win.Title = "Message";
    ShRegisterWindow(&Win);
}
