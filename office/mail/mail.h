/*
 * mail.h - Apex Mail's parts: the message store, MIME, the IMAP and SMTP clients
 * (mailstore.c, mailnet.c) and the windows (mail.c, mailitem.c).
 */
#pragma once
#include "ofc.h"

/* ------------------------------------------------------------ the folders */
enum { F_INBOX, F_DRAFTS, F_SENT, F_DELETED, F_OUTBOX, F_JUNK, F_COUNT };
extern const PCSTR FolderNames[F_COUNT];
extern const PCWSTR FolderDirs[F_COUNT];

typedef struct _MSGHDR {
    WCHAR File[48];             /* in its folder */
    CHAR From[160], To[300], Cc[300], Subject[200];
    LONG Day, Minute;           /* sent (OfcToday's days) */
    BOOLEAN Read, Flag, Attach;
    ULONG Size;
} MSGHDR;

typedef struct _ATTACH { CHAR Name[128]; PUCHAR Data; ULONG Len; } ATTACH;
typedef struct _MSGBODY {
    PCHAR Text;                 /* UTF-8, the plain text (from HTML when that's all there was) */
    ATTACH Att[16];
    ULONG AttCount;
} MSGBODY;

/* the account */
typedef struct _ACCOUNT {
    CHAR Name[64], Email[128];
    CHAR ImapHost[128], SmtpHost[128], User[128], Password[128];
    USHORT ImapPort, SmtpPort;
} ACCOUNT;
extern ACCOUNT Acct;
BOOLEAN AcctConfigured(VOID);
VOID    AcctLoad(VOID);
BOOLEAN AcctSave(VOID);
VOID    MyAddress(PCHAR Out, ULONG Size);           /* "Name <addr>" */

/* the store: AppData\Apex Mail */
extern WCHAR StoreRoot[260];
extern BOOLEAN StoreOk;
BOOLEAN StoreInit(VOID);
VOID    FolderPath(ULONG Folder, PWCHAR Out, ULONG Chars);
ULONG   LoadFolder(ULONG Folder, MSGHDR **List);        /* newest first; the caller frees the list */
VOID    SaveFlags(ULONG Folder, MSGHDR *List, ULONG Count);
ULONG   UnreadCount(ULONG Folder);
BOOLEAN StoreMessage(PCWSTR Dir, PCSTR Data, ULONG Len, PWCHAR NameOut, BOOLEAN Read);   /* a new file */
BOOLEAN MoveMessage(ULONG From, PCWSTR File, ULONG To);
VOID    NewFileName(PWCHAR Out, ULONG Chars);

/* MIME */
VOID    ParseHeaders(PCSTR Data, ULONG Len, MSGHDR *h);
BOOLEAN ParseBody(PCSTR Data, ULONG Len, MSGBODY *b);
VOID    FreeBody(MSGBODY *b);
BOOLEAN HeaderValue(PCSTR Data, ULONG Len, PCSTR Name, PCHAR Out, ULONG Size);   /* unfolded, words decoded */
VOID    BuildMessage(OFC_BUF *b, PCSTR From, PCSTR To, PCSTR Cc, PCSTR Subject, PCSTR Body, ATTACH *Att, ULONG AttCount, PCSTR InReplyTo);
VOID    DateHeader(LONG Day, LONG Minute, PCHAR Out, ULONG Size);
BOOLEAN ParseDateHeader(PCSTR s, PLONG Day, PLONG Minute);
VOID    AddressOnly(PCSTR In, PCHAR Out, ULONG Size);    /* "Ann <a@b>" -> "a@b" */
VOID    DisplayName(PCSTR In, PCHAR Out, ULONG Size);    /* "Ann <a@b>" -> "Ann" */
ULONG   SplitAddresses(PCSTR List, CHAR Out[][160], ULONG Max);

/* local mail: the accounts on this computer */
BOOLEAN IsLocalAddress(PCSTR Addr, PWCHAR InboxOut, ULONG Chars);
BOOLEAN DeliverLocal(PCSTR Addr, PCSTR Data, ULONG Len);

/* Send/Receive, on a thread of its own */
extern volatile LONG NetBusy, NetDone;
extern CHAR NetStatus[200];
extern ULONG NetNew;                                   /* messages downloaded by the last run */
extern volatile BOOLEAN NetTesting;                    /* the run is Test Account Settings: the item window answers it */
BOOLEAN NetStart(BOOLEAN Send, BOOLEAN Receive, BOOLEAN TestOnly);

/* the other things Outlook keeps: calendar, contacts, tasks (tab-separated lines) */
typedef struct _APPT { CHAR Subject[120], Location[80]; LONG Day, Start, End; BOOLEAN AllDay; PCHAR Notes; } APPT;
typedef struct _CONTACT { CHAR Name[80], Company[80], Title[80], Email[120], Phone[40], Mobile[40], Address[160]; PCHAR Notes; } CONTACT;
typedef struct _TASK { CHAR Subject[160]; LONG Due; UCHAR Priority; BOOLEAN Done; PCHAR Notes; } TASK;
#define MAX_ITEMS 400
extern APPT *Appts[MAX_ITEMS]; extern ULONG ApptCount;
extern CONTACT *Contacts[MAX_ITEMS]; extern ULONG ContactCount;
extern TASK *Tasks[MAX_ITEMS]; extern ULONG TaskCount;
VOID    ItemsLoad(VOID);
VOID    ItemsSave(VOID);

/* the item window: a message, an appointment, a contact, a task or the account */
enum { IE_MAIL, IE_APPT, IE_CONTACT, IE_TASK, IE_ACCOUNT };
VOID    ItemOpenMail(PCSTR To, PCSTR Cc, PCSTR Subject, PCSTR Body, PCWSTR DraftFile);
VOID    ItemOpenAppt(int Index, LONG Day, LONG Start);     /* -1: a new one */
VOID    ItemOpenContact(int Index);
VOID    ItemOpenTask(int Index);
VOID    ItemOpenAccount(VOID);
VOID    ItemInit(PAPEX_PROGRAM_ARGS Args);
BOOLEAN ItemIsOpen(VOID);
extern SHWINDOW ItemWin;

/* the main window, for the item window to tell */
VOID    MainChanged(VOID);                             /* the store or the items changed: reload, repaint */
extern SHWINDOW MainWin;
