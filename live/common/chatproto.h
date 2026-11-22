/*
 * chatproto.h - how Apex Chat and Apex Chat Server talk (Milestone 32). Lines of UTF-8 text,
 * fields separated by tabs, ended by a newline; tabs and newlines in a message are sent as \t, \n.
 *
 * On the local network (no server), every Apex Chat finds the others by itself:
 *   UDP 5191, broadcast   APXIM HELLO <name> <status> <away message>    "I'm here" (every 20 s, and on changes)
 *                         APXIM WHO                                       "who's here?" - everyone answers HELLO
 *                         APXIM BYE <name>                                signing off
 *                         APXIM SERVER <server name> <port>              a server's answer to WHO
 *   TCP 5190, peer to peer   MSG <from> <text>        one message, then the connection closes
 *                            TYPING <from>
 *
 * With Apex Chat Server (TCP 5190, one connection for the whole session):
 *   client  LOGIN <name> <password hash>, REGISTER <name> <password hash>, STATUS <status> <away>,
 *           MSG <to> <text>, TYPING <to>, PING, BYE
 *   server  WELCOME <name> <server name>, ERR <text>, BUDDY <name> <status> <away>, GONE <name>,
 *           MSG <from> <text>, OFFLINE <from> <when> <text> (sent while you were away), TYPING <from>, PONG
 *
 * Status: "on" (available), "away", "idle".
 */
#pragma once

#define CHAT_TCP_PORT 5190
#define CHAT_UDP_PORT 5191
#define CHAT_MAX_LINE 1200

/* splits Line (changed in place) into tab-separated fields; returns how many */
static inline int ChatFields(char *Line, char **Out, int Max)
{
    int n = 0;
    char *p = Line;
    while (*p && n < Max) {
        Out[n++] = p;
        while (*p && *p != '\t') p++;
        if (*p) *p++ = 0;
    }
    for (int i = 0; i < n; i++) {                          /* \t and \n back */
        char *r = Out[i], *w = Out[i];
        while (*r) {
            if (r[0] == '\\' && r[1] == 't') { *w++ = '\t'; r += 2; }
            else if (r[0] == '\\' && r[1] == 'n') { *w++ = '\n'; r += 2; }
            else if (r[0] == '\\' && r[1] == '\\') { *w++ = '\\'; r += 2; }
            else *w++ = *r++;
        }
        *w = 0;
    }
    return n;
}

/* appends Text escaped (no tabs or newlines) at Out[*Len], up to Max */
static inline void ChatEscape(char *Out, unsigned *Len, unsigned Max, const char *Text)
{
    for (const char *p = Text; *p && *Len + 3 < Max; p++) {
        if (*p == '\t') { Out[(*Len)++] = '\\'; Out[(*Len)++] = 't'; }
        else if (*p == '\n') { Out[(*Len)++] = '\\'; Out[(*Len)++] = 'n'; }
        else if (*p == '\\') { Out[(*Len)++] = '\\'; Out[(*Len)++] = '\\'; }
        else if (*p != '\r') Out[(*Len)++] = *p;
    }
    Out[*Len] = 0;
}

/* a line from fields: ChatLine(buf, size, "MSG", to, text, NULL) */
static inline unsigned ChatLine(char *Out, unsigned Max, const char *First, ...)
{
    unsigned n = 0;
    __builtin_va_list ap;
    __builtin_va_start(ap, First);
    for (const char *f = First; f; f = __builtin_va_arg(ap, const char *)) {
        if (n) { if (n + 1 < Max) Out[n++] = '\t'; }
        ChatEscape(Out, &n, Max, f);
    }
    __builtin_va_end(ap);
    if (n + 1 < Max) Out[n++] = '\n';
    Out[n] = 0;
    return n;
}

/* a password's hash, for the server to keep: FNV-1a over name and password, as 16 hex digits */
static inline void ChatHash(const char *Name, const char *Password, char *Out17)
{
    unsigned long long h = 1469598103934665603ULL;
    for (const char *p = "apexchat:"; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    for (const char *p = Name; *p; p++) { char c = *p >= 'A' && *p <= 'Z' ? *p + 32 : *p; h ^= (unsigned char)c; h *= 1099511628211ULL; }
    h ^= ':'; h *= 1099511628211ULL;
    for (const char *p = Password; *p; p++) { h ^= (unsigned char)*p; h *= 1099511628211ULL; }
    static const char hex[] = "0123456789abcdef";
    for (int i = 0; i < 16; i++) Out17[i] = hex[(h >> (60 - 4 * i)) & 15];
    Out17[16] = 0;
}
