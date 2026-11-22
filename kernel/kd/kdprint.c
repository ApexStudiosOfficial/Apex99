/*
 * kdprint.c - DbgPrint: kernel debug output to COM1 and an in-memory log
 */
#include "../inc/apex.h"

#define KD_LOG_SIZE 16384

static CHAR KdLog[KD_LOG_SIZE];
static ULONG KdLogHead;          /* total bytes ever written */
static BOOLEAN KdSerialPresent;

VOID KdInitSystem(VOID)
{
    WRITE_PORT_UCHAR(0x3F9, 0x00);
    WRITE_PORT_UCHAR(0x3FB, 0x80);
    WRITE_PORT_UCHAR(0x3F8, 0x01);
    WRITE_PORT_UCHAR(0x3F9, 0x00);
    WRITE_PORT_UCHAR(0x3FB, 0x03);
    WRITE_PORT_UCHAR(0x3FA, 0xC7);
    WRITE_PORT_UCHAR(0x3FC, 0x0B);
    KdSerialPresent = READ_PORT_UCHAR(0x3FD) != 0xFF;
}

static VOID KdpPutChar(CHAR c)
{
    if (KdSerialPresent) {
        int spin = 20000;
        while (!(READ_PORT_UCHAR(0x3FD) & 0x20) && --spin) { }
        WRITE_PORT_UCHAR(0x3F8, (UCHAR)c);
    }
    KdLog[KdLogHead % KD_LOG_SIZE] = c;
    KdLogHead++;
}

/* ------------------------------------------------------------ the event log
   Every line of kernel output becomes an event: when it happened, who said it (the text
   before the first ':'), and how serious it sounds. Event Viewer reads these. */
#define KD_EVENTS 512
static KD_EVENT KdEvents[KD_EVENTS];
static ULONG KdEventHead;              /* total events ever logged */
static ULONG KdEventBase;              /* events before this were cleared */
static CHAR KdLine[160];
static ULONG KdLineLen;
extern volatile ULONGLONG KeTickCount;

static BOOLEAN Has(PCSTR s, PCSTR w)
{
    for (; *s; s++) {
        ULONG i = 0;
        while (w[i] && s[i] && (s[i] | 0x20) == (w[i] | 0x20)) i++;
        if (!w[i]) return TRUE;
    }
    return FALSE;
}

UCHAR KdClassifyEvent(PCSTR Text)
{
    static const PCSTR errors[] = { "error", "fail", "stop ", "panic", "bugcheck", "fault", "exception", "can't", "cannot", "corrupt", "crash" };
    static const PCSTR warns[] = { "warn", "isn't", "not found", "missing", "timed out", "timeout", "ran dry", "retry", "unsupported", "doesn't", "no device", "unknown" };
    for (ULONG i = 0; i < ARRAYSIZE(errors); i++) if (Has(Text, errors[i])) return KD_EVENT_ERROR;
    for (ULONG i = 0; i < ARRAYSIZE(warns); i++) if (Has(Text, warns[i])) return KD_EVENT_WARNING;
    return KD_EVENT_INFO;
}

VOID KdLogEvent(UCHAR Level, PCSTR Source, PCSTR Text)
{
    ULONG f = KiDisableInterrupts();
    KD_EVENT *e = &KdEvents[KdEventHead % KD_EVENTS];
    e->Number = KdEventHead + 1;
    e->TimeMs = KeTickCount;
    e->Level = Level;
    ULONG i;
    for (i = 0; Source[i] && i < sizeof(e->Source) - 1; i++) e->Source[i] = Source[i];
    e->Source[i] = 0;
    for (i = 0; Text[i] && i < sizeof(e->Text) - 1; i++) e->Text[i] = Text[i];
    e->Text[i] = 0;
    KdEventHead++;
    KiRestoreInterrupts(f);
}

/* Milestone 32: F8 "Show boot messages": every line on the screen too, until the desktop */
BOOLEAN KdBootLogOn;
static ULONG KdBootLogY;
static VOID KdpBootLogLine(PCSTR Text)
{
    if (!InbvIsAvailable()) return;
    ULONG scale = InbvScreenHeight() >= 1400 ? 2 : 1, h = 18 * scale;
    if (KdBootLogY + h > InbvScreenHeight() || !KdBootLogY) {
        InbvSolidColorFill(0, 0, InbvScreenWidth(), InbvScreenHeight(), 0x000000);
        InbvDrawString(8, 4, "ApexOS boot messages (F8, Show boot messages)", 0x7FB2FF, scale);
        KdBootLogY = 4 + h + 4;
    }
    CHAR line[160];
    ULONG n = 0, max = (InbvScreenWidth() - 16) / (8 * scale);
    for (; Text[n] && n < max && n < sizeof(line) - 1; n++) line[n] = Text[n];
    line[n] = 0;
    InbvDrawString(8, KdBootLogY, line, 0xC0C0C0, scale);
    KdBootLogY += h;
}

/* a finished line of output: split "Source: text" */
static VOID KdpLine(VOID)
{
    KdLine[KdLineLen] = 0;
    if (KdBootLogOn) KdpBootLogLine(KdLine);
    PCHAR text = KdLine;
    while (*text == ' ' || *text == '\t') text++;
    if (!*text) { KdLineLen = 0; return; }
    CHAR src[24] = "Kernel";
    ULONG c = 0;
    while (text[c] && text[c] != ':' && text[c] != ' ' && c < 20) c++;
    if (text[c] == ':' && c > 0) {
        memcpy(src, text, c);
        src[c] = 0;
        text += c + 1;
        while (*text == ' ') text++;
    }
    KdLogEvent(KdClassifyEvent(text), src, text);
    KdLineLen = 0;
}

ULONG KdReadEvents(KD_EVENT *Out, ULONG Max)
{
    ULONG f = KiDisableInterrupts();
    ULONG first = KdEventHead > KD_EVENTS ? KdEventHead - KD_EVENTS : 0;
    if (first < KdEventBase) first = KdEventBase;
    ULONG n = MIN(KdEventHead - first, Max);
    first = KdEventHead - n;                            /* the newest Max of them */
    for (ULONG i = 0; i < n; i++) Out[i] = KdEvents[(first + i) % KD_EVENTS];
    KiRestoreInterrupts(f);
    return n;
}

VOID KdClearEvents(VOID) { ULONG f = KiDisableInterrupts(); KdEventBase = KdEventHead; KiRestoreInterrupts(f); }

ULONG DbgPrint(PCSTR Format, ...)
{
    CHAR buf[512];
    va_list ap;
    va_start(ap, Format);
    int n = _vsnprintf(buf, sizeof(buf), Format, ap);
    va_end(ap);
    if (n > (int)sizeof(buf) - 1) n = sizeof(buf) - 1;

    ULONG f = KiDisableInterrupts();
    for (int i = 0; i < n; i++) {
        if (buf[i] == '\n') KdpPutChar('\r');
        KdpPutChar(buf[i]);
        if (buf[i] == '\n') KdpLine();
        else if (buf[i] != '\r' && KdLineLen < sizeof(KdLine) - 1) KdLine[KdLineLen++] = buf[i];
    }
    KiRestoreInterrupts(f);
    return (ULONG)n;
}

ULONG KdReadLog(PCHAR Buffer, ULONG Size)
{
    ULONG f = KiDisableInterrupts();
    ULONG avail = MIN(KdLogHead, KD_LOG_SIZE);
    ULONG n = MIN(avail, Size ? Size - 1 : 0);
    ULONG start = KdLogHead - n;
    for (ULONG i = 0; i < n; i++)
        Buffer[i] = KdLog[(start + i) % KD_LOG_SIZE];
    if (Size) Buffer[n] = 0;
    KiRestoreInterrupts(f);
    return n;
}
