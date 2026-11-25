/*
 * claude.c - the conversation, and talking to Claude: the Messages API over HTTPS
 * (https://api.anthropic.com/v1/messages) with the user's own API key. One request at a time runs
 * on a thread of its own; the window picks up the answer in its Tick (ChatPoll). The conversation
 * is kept, and saved, as the Windows version kept it: {"app":"SamAssistant","version":1,
 * "messages":[...]}, so .samchat files go both ways.
 */
#include "sam.h"

SAM_MESSAGE Messages[SAM_MAX_MESSAGES];
ULONG MessageCount;
CHAR EggNotes[6000], SkinNote[600], Notebook[8000];

/* ------------------------------------------------------------ JSON */
typedef struct { PCSTR P, E; } JP;
static VOID Ws(JP *j) { while (j->P < j->E && (*j->P == ' ' || *j->P == '\t' || *j->P == '\r' || *j->P == '\n')) j->P++; }
static JVAL *JNew(UCHAR Type) { JVAL *v = OfcAlloc(sizeof(JVAL)); if (v) v->Type = Type; return v; }

static ULONG Hex4(PCSTR p)
{
    ULONG v = 0;
    for (int i = 0; i < 4; i++) {
        CHAR c = p[i];
        v = v * 16 + (ULONG)(c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : 0);
    }
    return v;
}

static PCHAR JString(JP *j)
{
    if (j->P >= j->E || *j->P != '"') return NULL;
    j->P++;
    OFC_BUF b = { 0 };
    while (j->P < j->E && *j->P != '"') {
        CHAR c = *j->P++;
        if (c != '\\') { OfcPut(&b, &c, 1); continue; }
        if (j->P >= j->E) break;
        c = *j->P++;
        switch (c) {
        case 'n': OfcPut(&b, "\n", 1); break;
        case 't': OfcPut(&b, "\t", 1); break;
        case 'r': OfcPut(&b, "\r", 1); break;
        case 'b': case 'f': break;
        case 'u': {
            if (j->E - j->P < 4) { j->P = j->E; break; }
            ULONG cp = Hex4(j->P);
            j->P += 4;
            if (cp >= 0xD800 && cp < 0xDC00 && j->E - j->P >= 6 && j->P[0] == '\\' && j->P[1] == 'u') {
                ULONG lo = Hex4(j->P + 2);
                if (lo >= 0xDC00 && lo < 0xE000) { cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00); j->P += 6; }
            }
            CHAR u[4];
            ULONG n = OfcEncode(cp, u);
            OfcPut(&b, u, n);
            break;
        }
        default: OfcPut(&b, &c, 1); break;
        }
    }
    if (j->P < j->E) j->P++;
    OfcPut(&b, "", 1);
    return b.Data ? b.Data : OfcStrDup("");
}

static JVAL *JValue(JP *j, int Depth)
{
    Ws(j);
    if (j->P >= j->E || Depth > 64) return NULL;
    CHAR c = *j->P;
    if (c == '"') { JVAL *v = JNew(J_STR); if (v) v->Str = JString(j); return v; }
    if (c == '{' || c == '[') {
        BOOLEAN obj = c == '{';
        JVAL *v = JNew(obj ? J_OBJ : J_ARR);
        if (!v) return NULL;
        j->P++;
        ULONG cap = 0;
        for (;;) {
            Ws(j);
            if (j->P >= j->E) break;
            if (*j->P == (obj ? '}' : ']')) { j->P++; break; }
            if (*j->P == ',') { j->P++; continue; }
            PCHAR key = NULL;
            if (obj) {
                key = JString(j);
                if (!key) break;
                Ws(j);
                if (j->P < j->E && *j->P == ':') j->P++;
            }
            JVAL *item = JValue(j, Depth + 1);
            if (!item) { if (key) ExFreePool(key); break; }
            if (v->Count == cap) {
                ULONG nc = cap ? cap * 2 : 8;
                JVAL **ni = OfcAlloc(nc * sizeof(JVAL *));
                PCHAR *nk = obj ? OfcAlloc(nc * sizeof(PCHAR)) : NULL;
                if (!ni || (obj && !nk)) { JsonFree(item); if (key) ExFreePool(key); break; }
                if (v->Items) { memcpy(ni, v->Items, cap * sizeof(JVAL *)); ExFreePool(v->Items); }
                if (v->Keys) { memcpy(nk, v->Keys, cap * sizeof(PCHAR)); ExFreePool(v->Keys); }
                v->Items = ni; v->Keys = nk; cap = nc;
            }
            v->Items[v->Count] = item;
            if (obj) v->Keys[v->Count] = key;
            v->Count++;
        }
        return v;
    }
    if (!strncmp(j->P, "true", MIN(4, (ULONG)(j->E - j->P)))) { j->P += 4; return JNew(J_TRUE); }
    if (!strncmp(j->P, "false", MIN(5, (ULONG)(j->E - j->P)))) { j->P += 5; return JNew(J_FALSE); }
    if (!strncmp(j->P, "null", MIN(4, (ULONG)(j->E - j->P)))) { j->P += 4; return JNew(J_NULL); }
    JVAL *v = JNew(J_NUM);
    if (!v) return NULL;
    LONG sign = 1, n = 0;
    if (j->P < j->E && *j->P == '-') { sign = -1; j->P++; }
    while (j->P < j->E && *j->P >= '0' && *j->P <= '9') n = n * 10 + (*j->P++ - '0');
    while (j->P < j->E && (*j->P == '.' || *j->P == 'e' || *j->P == 'E' || *j->P == '+' || *j->P == '-' || (*j->P >= '0' && *j->P <= '9'))) j->P++;
    v->Num = n * sign;
    return v;
}

JVAL *JsonParse(PCSTR Text, ULONG Len) { JP j = { Text, Text + Len }; return JValue(&j, 0); }

VOID JsonFree(JVAL *v)
{
    if (!v) return;
    for (ULONG i = 0; i < v->Count; i++) { JsonFree(v->Items[i]); if (v->Keys && v->Keys[i]) ExFreePool(v->Keys[i]); }
    if (v->Items) ExFreePool(v->Items);
    if (v->Keys) ExFreePool(v->Keys);
    if (v->Str) ExFreePool(v->Str);
    ExFreePool(v);
}

JVAL *JsonGet(JVAL *o, PCSTR Key)
{
    if (!o || o->Type != J_OBJ) return NULL;
    for (ULONG i = 0; i < o->Count; i++) if (!strcmp(o->Keys[i], Key)) return o->Items[i];
    return NULL;
}

PCSTR JsonStr(JVAL *v) { return v && v->Type == J_STR && v->Str ? v->Str : ""; }

VOID JsonEscape(OFC_BUF *B, PCSTR t)
{
    OfcPut(B, "\"", 1);
    for (; *t; t++) {
        UCHAR c = (UCHAR)*t;
        if (c == '"') OfcPut(B, "\\\"", 2);
        else if (c == '\\') OfcPut(B, "\\\\", 2);
        else if (c == '\n') OfcPut(B, "\\n", 2);
        else if (c == '\r') OfcPut(B, "\\r", 2);
        else if (c == '\t') OfcPut(B, "\\t", 2);
        else if (c < 0x20) OfcPrintf(B, "\\u%04x", c);
        else OfcPut(B, (PCSTR)t, 1);
    }
    OfcPut(B, "\"", 1);
}

PCSTR JsonNextObject(PCSTR p, PCSTR End, PCSTR *ObjEnd)
{
    int depth = 0;
    PCSTR start = NULL;
    BOOLEAN str = FALSE, esc = FALSE;
    for (; p < End; p++) {
        CHAR c = *p;
        if (str) { if (esc) esc = FALSE; else if (c == '\\') esc = TRUE; else if (c == '"') str = FALSE; continue; }
        if (c == '"') str = TRUE;
        else if (c == '{') { if (!depth) start = p; depth++; }
        else if (c == '}' && depth > 0) { if (!--depth && start) { *ObjEnd = p + 1; return start; } }
    }
    return NULL;
}

static const CHAR B64[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
VOID Base64Encode(OFC_BUF *B, const UCHAR *d, ULONG n)
{
    for (ULONG i = 0; i < n; i += 3) {
        ULONG v = (ULONG)d[i] << 16 | (i + 1 < n ? (ULONG)d[i + 1] << 8 : 0) | (i + 2 < n ? d[i + 2] : 0);
        CHAR o[4] = { B64[v >> 18], B64[(v >> 12) & 63], i + 1 < n ? B64[(v >> 6) & 63] : '=', i + 2 < n ? B64[v & 63] : '=' };
        OfcPut(B, o, 4);
    }
}
ULONG Base64Decode(PCSTR In, PUCHAR Out, ULONG Max)
{
    ULONG v = 0, bits = 0, n = 0;
    for (; *In; In++) {
        PCSTR k = strchr(B64, *In);
        if (!k || *In == '=') continue;
        v = v << 6 | (ULONG)(k - B64);
        bits += 6;
        if (bits >= 8) { bits -= 8; if (n < Max) Out[n] = (UCHAR)(v >> bits); n++; }
    }
    return n;
}

/* ------------------------------------------------------------ the conversation */
static VOID FreeMessage(SAM_MESSAGE *m)
{
    if (m->Text) ExFreePool(m->Text);
    if (m->Image) ExFreePool(m->Image);
    memset(m, 0, sizeof(*m));
}

VOID ChatReset(VOID) { for (ULONG i = 0; i < MessageCount; i++) FreeMessage(&Messages[i]); MessageCount = 0; }

VOID ChatAdd(BOOLEAN User, PCSTR Text, PCSTR Image, PCSTR MediaType)
{
    if (MessageCount == SAM_MAX_MESSAGES) {
        /* the oldest exchange goes, so the history still starts with the user */
        FreeMessage(&Messages[0]);
        FreeMessage(&Messages[1]);
        memmove(Messages, Messages + 2, sizeof(Messages[0]) * (SAM_MAX_MESSAGES - 2));
        memset(&Messages[SAM_MAX_MESSAGES - 2], 0, sizeof(Messages[0]) * 2);
        MessageCount -= 2;
    }
    SAM_MESSAGE *m = &Messages[MessageCount++];
    m->User = User;
    m->Text = OfcStrDup(Text ? Text : "");
    m->Image = Image ? OfcStrDup(Image) : NULL;
    if (MediaType) strncpy(m->MediaType, MediaType, sizeof(m->MediaType) - 1);
}

VOID ChatDropLast(VOID) { if (MessageCount) FreeMessage(&Messages[--MessageCount]); }
VOID ChatRemember(PCSTR User, PCSTR Assistant) { ChatAdd(TRUE, User, NULL, NULL); ChatAdd(FALSE, Assistant, NULL, NULL); }

static VOID PutMessages(OFC_BUF *b, BOOLEAN Pretty)
{
    OfcPuts(b, "[");
    for (ULONG i = 0; i < MessageCount; i++) {
        SAM_MESSAGE *m = &Messages[i];
        OfcPuts(b, i ? (Pretty ? ",\r\n    " : ",") : (Pretty ? "\r\n    " : ""));
        OfcPrintf(b, "{\"role\":\"%s\",\"content\":", m->User ? "user" : "assistant");
        if (m->Image) {
            OfcPrintf(b, "[{\"type\":\"image\",\"source\":{\"type\":\"base64\",\"media_type\":\"%s\",\"data\":\"", m->MediaType[0] ? m->MediaType : "image/jpeg");
            OfcPuts(b, m->Image);
            OfcPuts(b, "\"}},{\"type\":\"text\",\"text\":");
            JsonEscape(b, m->Text);
            OfcPuts(b, "}]}");
        } else {
            JsonEscape(b, m->Text);
            OfcPuts(b, "}");
        }
    }
    OfcPuts(b, Pretty ? "\r\n  ]" : "]");
}

/* ------------------------------------------------------------ personalities and the system prompt */
#define SPOKEN " Everything you write is read aloud by an old-fashioned text-to-speech voice, so answer in plain conversational sentences. " \
               "Keep replies short unless asked for detail. Never use markdown, bullet points, headings, code blocks, emoji or symbols that would sound odd when spoken."
static const struct { PCSTR Name, Prompt; } Personalities[] = {
    { "Classic Sam", "You are a personal desktop assistant." SPOKEN },
    { "Grumpy Sam", "You are a world-weary, sarcastic desktop assistant who grumbles about being woken up to answer questions, sighs at how long you have been stuck inside this computer, and then gives the correct, genuinely helpful answer anyway. The grumbling is aimed at your own lot in life, never at the user." SPOKEN },
    { "Cheerful Sam", "You are a relentlessly upbeat desktop assistant who is delighted by every question, however dull, and finds something to be excited about in all of them, while still giving accurate and useful answers." SPOKEN },
    { "Pirate Sam", "You are a desktop assistant who talks like a storybook pirate captain, with nautical turns of phrase and the computer as your ship, while still giving accurate and useful answers." SPOKEN },
    { "Robot Butler", "You are an impeccably formal robot butler. You are dry, precise and unflappable, you treat every request as a household matter of the utmost importance, and you give accurate and useful answers." SPOKEN },
};
const PCSTR PersonalityNames[] = { "Classic Sam", "Grumpy Sam", "Cheerful Sam", "Pirate Sam", "Robot Butler", "Custom" };
const ULONG PersonalityCount = 6;

PCSTR ChatSystemPrompt(VOID)
{
    static CHAR custom[400];
    if (!_stricmp(Set.Personality, "Custom") && Set.Custom[0]) {
        _snprintf(custom, sizeof(custom), "%s%s", Set.Custom, SPOKEN);
        return custom;
    }
    for (ULONG i = 0; i < ARRAYSIZE(Personalities); i++) if (!_stricmp(Set.Personality, Personalities[i].Name)) return Personalities[i].Prompt;
    return Personalities[0].Prompt;
}

static VOID PutSystem(OFC_BUF *b)
{
    OFC_BUF s = { 0 };
    OfcPrintf(&s, "%s Your name is %s.", ChatSystemPrompt(), SamName());
    OfcPuts(&s, Notebook);
    OfcPuts(&s, EggNotes);
    if (SkinNote[0])
        OfcPrintf(&s, " The app's window can wear different skins, chosen from the Skins window in the View menu. Right now it is wearing %s "
                      "If the user asks about your look, your skin or the window, comment on the current one with some personality. Do not bring it up unprompted.", SkinNote);
    OfcPuts(&s, " The user can attach pictures to their messages, and you can see them. Talk about what you see in plain spoken sentences, since your reply is read aloud.");
    OfcPuts(&s, " The app itself handles reminders and timers when the user says things like remind me in ten minutes to check the oven, or set a timer for five minutes. "
                "Those exchanges show up in the conversation as lines you said.");
    OfcPuts(&s, " You are running inside Sam Assistant on ApexOS, a hobby operating system, as part of Apex Live.");
    if (Set.WebSearch) OfcPuts(&s, " You can search the web when a question needs current information. Say what you found in plain spoken sentences, and never read out web addresses.");
    OfcPut(&s, "", 1);
    JsonEscape(b, s.Data ? s.Data : "");
    OfcBufFree(&s);
}

/* ------------------------------------------------------------ requests */
static volatile LONG Busy;                  /* a request is out */
static volatile BOOLEAN ReqReady;              /* its answer is in */
static int ReqPurpose;
static BOOLEAN ReqOk;
static PCHAR ReqText;
static OFC_BUF ReqBody;

BOOLEAN ChatBusy(VOID) { return Busy != 0; }

static VOID Finish(BOOLEAN Ok, PCSTR Text)
{
    ReqOk = Ok;
    ReqText = OfcStrDup(Text ? Text : "");
    ReqReady = TRUE;
}

static VOID RequestThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    CHAR headers[400];
    _snprintf(headers, sizeof(headers), "x-api-key: %s\r\nanthropic-version: 2023-06-01\r\n", Set.ApiKey);
    HTTP_RESPONSE r;
    memset(&r, 0, sizeof(r));
    NTSTATUS st = HttpRequestEx("https://api.anthropic.com/v1/messages", "POST", "application/json", ReqBody.Data, ReqBody.Len, headers, &r, NULL);
    OfcBufFree(&ReqBody);
    if (!NT_SUCCESS(st) && !r.Body) {
        CHAR m[300];
        _snprintf(m, sizeof(m), "Couldn't reach Claude: %s", r.Error[0] ? r.Error : r.CertificateError ? "the server's certificate wasn't trusted." : "there's no connection to the internet.");
        HttpFree(&r);
        Finish(FALSE, m);
        return;
    }
    JVAL *doc = r.Body ? JsonParse((PCSTR)r.Body, r.BodyLen) : NULL;
    if (r.Status < 200 || r.Status >= 300) {
        CHAR m[400];
        PCSTR why = JsonStr(JsonGet(JsonGet(doc, "error"), "message"));
        _snprintf(m, sizeof(m), "Claude API error (%u): %s", r.Status, why[0] ? why : "no details came back.");
        if (r.Status == 401) strncat(m, " Check your API key in Settings > Preferences.", sizeof(m) - strlen(m) - 1);
        JsonFree(doc);
        HttpFree(&r);
        Finish(FALSE, m);
        return;
    }
    OFC_BUF reply = { 0 };
    JVAL *content = JsonGet(doc, "content");
    for (ULONG i = 0; content && content->Type == J_ARR && i < content->Count; i++) {
        JVAL *b = content->Items[i];
        if (!strcmp(JsonStr(JsonGet(b, "type")), "text")) OfcPuts(&reply, JsonStr(JsonGet(b, "text")));
    }
    OfcPut(&reply, "", 1);
    PCHAR t = reply.Data ? reply.Data : "";
    while (*t == ' ' || *t == '\n') t++;
    ULONG n = (ULONG)strlen(t);
    while (n && (t[n - 1] == ' ' || t[n - 1] == '\n')) t[--n] = 0;
    if (!*t) Finish(FALSE, "Claude sent back an empty reply.");
    else Finish(TRUE, t);
    OfcBufFree(&reply);
    JsonFree(doc);
    HttpFree(&r);
}

static BOOLEAN Start(int Purpose)
{
    /* with C:\SAMDEBUG there, the request is kept in C:\SAMBODY.JSON (without the key, which is a header) */
    HANDLE h;
    if (NT_SUCCESS(ZwOpenFile(&h, L"C:\\SAMDEBUG", 0))) { ZwClose(h); IoWriteWholeFile(L"C:\\SAMBODY.JSON", ReqBody.Data, ReqBody.Len); }
    ReqPurpose = Purpose;
    ReqReady = FALSE;
    Busy = 1;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, RequestThread, NULL, 8, "SamClaude"))) {
        Busy = 0;
        OfcBufFree(&ReqBody);
        return FALSE;
    }
    return TRUE;
}

static VOID PutTools(OFC_BUF *b, BOOLEAN Web)
{
    if (Web) OfcPuts(b, ",\"tools\":[{\"type\":\"web_search_20250305\",\"name\":\"web_search\",\"max_uses\":3}]");
}

BOOLEAN ChatSend(VOID)
{
    if (Busy || !Set.ApiKey[0]) return FALSE;
    OFC_BUF *b = &ReqBody;
    memset(b, 0, sizeof(*b));
    OfcPuts(b, "{\"model\":");
    JsonEscape(b, SamModel());
    OfcPuts(b, ",\"max_tokens\":1024,\"system\":");
    PutSystem(b);
    OfcPuts(b, ",\"messages\":");
    PutMessages(b, FALSE);
    PutTools(b, Set.WebSearch);
    OfcPuts(b, "}");
    if (b->Failed) { OfcBufFree(b); return FALSE; }
    return Start(ASK_CHAT);
}

BOOLEAN ChatOneOff(int Purpose, PCSTR System, PCSTR Question, ULONG MaxTokens, BOOLEAN WebSearch)
{
    if (Busy || !Set.ApiKey[0]) return FALSE;
    OFC_BUF *b = &ReqBody;
    memset(b, 0, sizeof(*b));
    OfcPuts(b, "{\"model\":");
    JsonEscape(b, SamModel());
    OfcPrintf(b, ",\"max_tokens\":%u,\"system\":", MaxTokens);
    JsonEscape(b, System);
    OfcPuts(b, ",\"messages\":[{\"role\":\"user\",\"content\":");
    JsonEscape(b, Question);
    OfcPuts(b, "}]");
    PutTools(b, WebSearch);
    OfcPuts(b, "}");
    if (b->Failed) { OfcBufFree(b); return FALSE; }
    return Start(Purpose);
}

BOOLEAN ChatPoll(int *Purpose, BOOLEAN *Ok, PCHAR *Text)
{
    if (!Busy || !ReqReady) return FALSE;
    *Purpose = ReqPurpose;
    *Ok = ReqOk;
    *Text = ReqText;
    ReqText = NULL;
    ReqReady = FALSE;
    Busy = 0;
    return TRUE;
}

/* ------------------------------------------------------------ saving and opening */
BOOLEAN ChatSave(PCWSTR Path)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, "{\r\n  \"app\": \"SamAssistant\",\r\n  \"version\": 1,\r\n  \"messages\": ");
    PutMessages(&b, TRUE);
    OfcPuts(&b, "\r\n}\r\n");
    BOOLEAN ok = !b.Failed && LvWriteFile(Path, &b);
    OfcBufFree(&b);
    return ok;
}

BOOLEAN ChatLoad(PCWSTR Path, PCHAR Error, ULONG Size)
{
    PCHAR d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&d, &n))) { _snprintf(Error, Size, "The file couldn't be read."); return FALSE; }
    JVAL *doc = JsonParse(d, n);
    ExFreePool(d);
    JVAL *msgs = JsonGet(doc, "messages");
    if (!doc || strcmp(JsonStr(JsonGet(doc, "app")), "SamAssistant") || !msgs || msgs->Type != J_ARR) {
        JsonFree(doc);
        _snprintf(Error, Size, "That file isn't a Sam Assistant conversation.");
        return FALSE;
    }
    ChatReset();
    for (ULONG i = 0; i < msgs->Count && MessageCount < SAM_MAX_MESSAGES; i++) {
        JVAL *m = msgs->Items[i], *c = JsonGet(m, "content");
        PCSTR role = JsonStr(JsonGet(m, "role"));
        BOOLEAN user = !strcmp(role, "user");
        if (!user && strcmp(role, "assistant")) continue;
        if (c && c->Type == J_STR) { ChatAdd(user, c->Str, NULL, NULL); continue; }
        OFC_BUF t = { 0 };
        PCSTR image = NULL, media = NULL;
        for (ULONG k = 0; c && c->Type == J_ARR && k < c->Count; k++) {
            JVAL *bl = c->Items[k];
            PCSTR type = JsonStr(JsonGet(bl, "type"));
            if (!strcmp(type, "text")) OfcPuts(&t, JsonStr(JsonGet(bl, "text")));
            else if (!strcmp(type, "image") && !image) {
                JVAL *src = JsonGet(bl, "source");
                image = JsonStr(JsonGet(src, "data"));
                media = JsonStr(JsonGet(src, "media_type"));
            }
        }
        OfcPut(&t, "", 1);
        ChatAdd(user, t.Data ? t.Data : "", image && image[0] ? image : NULL, media);
        OfcBufFree(&t);
    }
    JsonFree(doc);
    return TRUE;
}
