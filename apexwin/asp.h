/*
 * asp.h - the Apex Server Protocol: how Apex Server Connect and the SysAdmin Console talk to
 * an ApexOS Server (TCP port 4040). Text lines, like POP3 or FTP's control connection:
 *
 *   client: COMMAND arguments\n
 *   server: +OK text\n        or  -ERR why\n
 *           +OK 3 lines\n line\n line\n line\n         (a list: the count first)
 *           +OK 1234 bytes\n <1234 bytes>               (a file)
 *
 *   HELLO                     the server's name and version (no sign-in needed)
 *   LOGIN user|password       sign in with an account on the server ("-" for none)
 *   INFO                      Name=, Edition=, Build=, Address=, Uptime=, Memory=, roles...
 *   SHARES                    name|description per line
 *   LIST /Share/folder        D|name|size|time  or  F|name|size|time  (time: 100 ns since 1601)
 *   GET /Share/file           the file
 *   PUT /Share/file size      then the bytes; +OK when it's saved
 *   MKDIR /Share/folder       DELETE /Share/item
 *   EVENTS n                  the last n events: level|time|source|text
 *   SESSIONS                  address|user|signed in|requests
 *   ROLE files|web|admin on|off          (administrators)
 *   MESSAGE text              shown on the server's screen
 *   RESTART  SHUTDOWN         (administrators)
 *   QUIT
 *
 * Files need the File Server role; INFO, EVENTS, SESSIONS, ROLE, MESSAGE, RESTART and
 * SHUTDOWN need Remote Administration (and the last four an administrator's account).
 * Nothing is encrypted: it's for a home or office network, like SMB 1 was.
 */
#pragma once
#include "shell.h"

#define ASP_PORT        4040
#define ASP_MAX_FILE    (16u << 20)     /* files up to 16 MB go across */

typedef struct _ASP_LINK {
    PNET_SOCKET Sock;
    CHAR Buf[2048];
    ULONG Len, Pos;
} ASP_LINK;

/* a line (without \r\n); FALSE: the connection closed, or nothing came for TimeoutMs */
BOOLEAN AspReadLine(ASP_LINK *l, PCHAR Out, ULONG Size, ULONG TimeoutMs);
/* exactly Length bytes (what's buffered first) */
BOOLEAN AspReadBytes(ASP_LINK *l, PVOID Out, ULONG Length, ULONG TimeoutMs);
BOOLEAN AspSend(ASP_LINK *l, PCSTR Format, ...);
BOOLEAN AspSendBytes(ASP_LINK *l, const VOID *Data, ULONG Length);

/* ------------------------------------------------------------ the client side (aspclient.c) */
typedef struct _ASP_CLIENT {
    ASP_LINK Link;
    BOOLEAN Connected, Admin;
    CHAR Server[96];                    /* what HELLO said */
    CHAR Error[160];                    /* why the last call failed, for people */
} ASP_CLIENT;

NTSTATUS AspcConnect(ASP_CLIENT *c, PCSTR Host, PCSTR User, PCSTR Password);
/* sends a command; TRUE for +OK. Reply gets the rest of the first line. */
BOOLEAN  AspcCommand(ASP_CLIENT *c, PCHAR Reply, ULONG Size, PCSTR Format, ...);
/* after a list's +OK: its lines, Count of them, each Width bytes apart in Out */
ULONG    AspcReadList(ASP_CLIENT *c, PCSTR Reply, PCHAR Out, ULONG Width, ULONG Max);
VOID     AspcClose(ASP_CLIENT *c);

/* the Workstation tools (sysadmin.c) */
extern SHWINDOW SysAdminWindow, ServerConnectWindow;
VOID SysAdminInitialize(VOID);

/* the server (server.c) */
extern SHWINDOW ServerManagerWindow;
VOID ServerInitialize(VOID);
VOID ServerStartRoles(VOID);            /* at boot, on ApexOS Server */
