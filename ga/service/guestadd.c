/*
 * guestadd.c - Apex Guest Additions: what ApexOS does with VirtualBox's host services.
 *
 *  - Shared clipboard: text copied on the host can be pasted in ApexOS and the other way
 *    round (VBoxSharedClipboard, the protocol every Guest Additions version speaks).
 *  - Shared folders: drive letters (fs/vboxsf).
 *  - Drag and drop from the host: files and folders dropped on the VM's window land in the
 *    folder window under the pointer, or on the desktop; dropped text goes to the clipboard
 *    (VBoxDragAndDropSvc, protocol 3).
 *
 * The transport (HGCM) is in drivers/input/vboxguest.c. Each service has a thread that
 * waits for the host's messages.
 */
#include "ga.h"

static ULONG Utf8ToUtf16(PWCHAR Out, ULONG Max, PCSTR In, ULONG Len)
{
    ULONG n = 0;
    for (ULONG i = 0; i < Len && n + 2 < Max;) {
        UCHAR c = (UCHAR)In[i];
        ULONG cp, extra;
        if (c < 0x80) { cp = c; extra = 0; }
        else if ((c & 0xE0) == 0xC0) { cp = c & 0x1F; extra = 1; }
        else if ((c & 0xF0) == 0xE0) { cp = c & 0x0F; extra = 2; }
        else { cp = c & 0x07; extra = 3; }
        i++;
        for (ULONG k = 0; k < extra && i < Len; k++, i++) cp = (cp << 6) | ((UCHAR)In[i] & 0x3F);
        if (cp >= 0x10000) { cp -= 0x10000; Out[n++] = (WCHAR)(0xD800 + (cp >> 10)); Out[n++] = (WCHAR)(0xDC00 + (cp & 0x3FF)); }
        else Out[n++] = (WCHAR)cp;
    }
    Out[n] = 0;
    return n;
}

/* ================================================================ the shared clipboard */
#define SHCL_MSG_QUIT           1
#define SHCL_MSG_READ_DATA      2
#define SHCL_MSG_FORMATS        3
#define SHCL_FN_GET_WAIT        1
#define SHCL_FN_REPORT_FORMATS  2
#define SHCL_FN_READ_DATA       3
#define SHCL_FN_WRITE_DATA      4
#define SHCL_FMT_UNICODETEXT    1
#define VINF_BUFFER_OVERFLOW    41

ULONG ClipClient;
static ULONG ClipFromHostHash;           /* what the host gave us last: not to be announced back */
static ULONG ClipSeenHash;

static ULONG Hash(PCSTR s, ULONG n)
{
    ULONG h = 2166136261u;
    for (ULONG i = 0; i < n; i++) h = (h ^ (UCHAR)s[i]) * 16777619u;
    return h ^ n;
}

/* the host's text into ApexOS's clipboard (which Windows programs share) */
static VOID ClipFetchFromHost(VOID)
{
    ULONG size = 0x10000;
    for (int tries = 0; tries < 3; tries++) {
        PWCHAR buf = ExAllocatePoolZero(NonPagedPool, size + 2, 'pCaG');
        if (!buf) return;
        VBOX_HGCM_ARG a[3] = { VBOX_U32(SHCL_FMT_UNICODETEXT), VBOX_BUF(buf, size, 2), VBOX_U32(0) };
        LONG rc = VBoxHgcmCall(ClipClient, SHCL_FN_READ_DATA, a, 3, 10000);
        ULONG got = (ULONG)a[2].Value;
        if (rc == VINF_BUFFER_OVERFLOW || got > size) {
            ExFreePool(buf);
            size = got + 16;
            if (size > 4 * 1024 * 1024) return;
            continue;
        }
        if (rc >= 0) {
            ULONG chars = MIN(got, size) / 2;
            while (chars && !buf[chars - 1]) chars--;
            /* CRLF stays: ApexOS's editors take either */
            PCHAR u = ExAllocatePoolWithTag(NonPagedPool, chars * 3 + 4, 'pCaG');
            if (u) {
                ULONG n = ShUtf16ToUtf8(u, chars * 3 + 4, buf, chars);
                ClipFromHostHash = ClipSeenHash = Hash(u, n);
                ShSetClipboardText(u, n);
                ExFreePool(u);
            }
        }
        ExFreePool(buf);
        return;
    }
}

/* the host asks for what we have */
static VOID ClipSendToHost(ULONG Formats)
{
    if (!(Formats & SHCL_FMT_UNICODETEXT)) {
        VBOX_HGCM_ARG a[2] = { VBOX_U32(Formats), VBOX_BUF(NULL, 0, 1) };
        VBoxHgcmCall(ClipClient, SHCL_FN_WRITE_DATA, a, 2, 10000);
        return;
    }
    ULONG len = 0;
    PCSTR t = ShGetClipboardText(&len);
    ULONG chars = 0;
    PWCHAR w = ExAllocatePoolZero(NonPagedPool, (len + 1) * 2 + 4, 'pCaG');
    if (!w) return;
    if (t && len) chars = Utf8ToUtf16(w, len + 2, t, len);
    w[chars] = 0;
    VBOX_HGCM_ARG a[2] = { VBOX_U32(SHCL_FMT_UNICODETEXT), VBOX_BUF(w, (chars + 1) * 2, 1) };
    VBoxHgcmCall(ClipClient, SHCL_FN_WRITE_DATA, a, 2, 10000);
    ExFreePool(w);
}

static VOID ClipThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        if (!ClipClient && !NT_SUCCESS(VBoxHgcmConnect("VBoxSharedClipboard", &ClipClient))) {
            ClipClient = 0;
            KeSleepMs(30000);
            continue;
        }
        VBOX_HGCM_ARG a[2] = { VBOX_U32(0), VBOX_U32(0) };
        LONG rc = VBoxHgcmCall(ClipClient, SHCL_FN_GET_WAIT, a, 2, 0xFFFFFFFF);
        if (rc < 0) {
            DbgPrint("GuestAdditions: clipboard wait failed (%d)\n", rc);
            VBoxHgcmDisconnect(ClipClient);
            ClipClient = 0;
            KeSleepMs(5000);
            continue;
        }
        ULONG msg = (ULONG)a[0].Value, fmts = (ULONG)a[1].Value;
        if (msg == SHCL_MSG_QUIT) { VBoxHgcmDisconnect(ClipClient); ClipClient = 0; KeSleepMs(5000); }
        else if (msg == SHCL_MSG_FORMATS && (fmts & SHCL_FMT_UNICODETEXT)) ClipFetchFromHost();
        else if (msg == SHCL_MSG_READ_DATA) ClipSendToHost(fmts);
    }
}

/* ApexOS's clipboard changed: the host hears there is text */
static VOID ClipWatchThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        KeSleepMs(400);
        if (!ClipClient) continue;
        ULONG len = 0;
        PCSTR t = ShGetClipboardText(&len);
        ULONG h = t ? Hash(t, len) : 0;
        if (h == ClipSeenHash) continue;
        ClipSeenHash = h;
        if (h == ClipFromHostHash) continue;
        VBOX_HGCM_ARG a[1] = { VBOX_U32(t && len ? SHCL_FMT_UNICODETEXT : 0) };
        VBoxHgcmCall(ClipClient, SHCL_FN_REPORT_FORMATS, a, 1, 10000);
    }
}

/* ================================================================ drag and drop from the host */
#define DND_HOST_ENTER          200
#define DND_HOST_MOVE           201
#define DND_HOST_LEAVE          202
#define DND_HOST_DROPPED        203
#define DND_HOST_CANCEL         204
#define DND_HOST_SND_DATA       205
#define DND_HOST_SND_DIR        207
#define DND_HOST_SND_FILE_DATA  208
#define DND_HOST_SND_FILE_HDR   209
#define DND_HOST_SND_DATA_HDR   210
#define DND_FN_CONNECT          10
#define DND_FN_REPORT_FEATURES  12
#define DND_FN_GET_NEXT         300
#define DND_FN_HG_ACK_OP        400
#define DND_FN_HG_REQ_DATA      401
#define DND_FN_HG_PROGRESS      402
#define DND_ACTION_IGNORE       0
#define DND_ACTION_COPY         1
#define DND_PROGRESS_ERROR      4
#define DND_CHUNK               0x10000

ULONG DndClient;
static CHAR DndFormats[2048];
static volatile BOOLEAN DndOver;          /* something is being dragged over the VM */
static volatile LONG DndX = -1, DndY = -1;

BOOLEAN GaDragActive(PLONG X, PLONG Y)
{
    if (DndOver) { *X = DndX; *Y = DndY; }
    return DndOver;
}

static LONG DndNext(PULONG Msg, PULONG Parms)
{
    VBOX_HGCM_ARG a[3] = { VBOX_U32(0), VBOX_U32(0), VBOX_U32(1) };
    LONG rc = VBoxHgcmCall(DndClient, DND_FN_GET_NEXT, a, 3, 0xFFFFFFFF);
    *Msg = (ULONG)a[0].Value;
    *Parms = (ULONG)a[1].Value;
    return rc;
}

static LONG DndAck(ULONG Action)
{
    VBOX_HGCM_ARG a[2] = { VBOX_U32(0), VBOX_U32(Action) };
    return VBoxHgcmCall(DndClient, DND_FN_HG_ACK_OP, a, 2, 10000);
}

/* ENTER, MOVE and DROPPED carry the same eight things */
static LONG DndAction(ULONG Msg, PULONG X, PULONG Y, PULONG All)
{
    PCHAR fmts = ExAllocatePoolZero(NonPagedPool, DND_CHUNK, 'dDaG');
    if (!fmts) return -8;
    VBOX_HGCM_ARG a[8] = { VBOX_U32(0), VBOX_U32(0), VBOX_U32(0), VBOX_U32(0), VBOX_U32(0), VBOX_U32(0),
                           VBOX_BUF(fmts, DND_CHUNK, 2), VBOX_U32(0) };
    LONG rc = VBoxHgcmCall(DndClient, Msg, a, 8, 10000);
    if (rc >= 0) {
        *X = (ULONG)a[2].Value;
        *Y = (ULONG)a[3].Value;
        if (All) *All = (ULONG)a[5].Value;
        if (Msg == DND_HOST_ENTER) {
            ULONG n = MIN((ULONG)a[7].Value, (ULONG)sizeof(DndFormats) - 1);
            memcpy(DndFormats, fmts, n);
            DndFormats[n] = 0;
        }
    }
    ExFreePool(fmts);
    return rc;
}

/* one of the formats the host offered (they're separated by CR LF) */
static BOOLEAN DndPickFormat(PCHAR Out, ULONG Size, BOOLEAN *Files)
{
    PCSTR want[] = { "text/uri-list", "text/plain;charset=utf-8", "UTF8_STRING", "text/plain", "TEXT", "STRING" };
    for (ULONG w = 0; w < ARRAYSIZE(want); w++) {
        PCSTR p = DndFormats;
        while (*p) {
            PCSTR e = p;
            while (*e && *e != '\r' && *e != '\n') e++;
            ULONG n = (ULONG)(e - p);
            if (n == strlen(want[w]) && !memcmp(p, want[w], n)) {
                strncpy(Out, want[w], Size - 1);
                Out[Size - 1] = 0;
                *Files = w == 0;
                return TRUE;
            }
            p = e;
            while (*p == '\r' || *p == '\n') p++;
        }
    }
    return FALSE;
}

/* the folder a drop at (X, Y) goes into: a folder window there, else the desktop */
static BOOLEAN DndTarget(LONG X, LONG Y, PWCHAR Out, ULONG Chars)
{
    if (ExplorerFolderAt(X, Y, Out, Chars)) return TRUE;
    return ShGetDesktopPath(Out, Chars, TRUE);
}

/* a name from the host ("dir/sub/file.txt") as a path under Base; no way out of Base */
static BOOLEAN DndPath(PCWSTR Base, PCSTR Name, ULONG Len, PWCHAR Out, ULONG Chars)
{
    WCHAR rel[260];
    ULONG n = Utf8ToUtf16(rel, ARRAYSIZE(rel), Name, Len);
    while (n && !rel[n - 1]) n--;
    rel[n] = 0;
    WCHAR clean[260];
    ULONG k = 0;
    PCWSTR p = rel;
    while (*p) {
        while (*p == '/' || *p == '\\') p++;
        PCWSTR s = p;
        while (*p && *p != '/' && *p != '\\') p++;
        ULONG cl = (ULONG)(p - s);
        if (!cl || (cl == 1 && s[0] == '.') || (cl == 2 && s[0] == '.' && s[1] == '.')) continue;
        if (k + cl + 2 >= ARRAYSIZE(clean)) return FALSE;
        if (k) clean[k++] = '\\';
        for (ULONG i = 0; i < cl; i++) clean[k++] = wcschr(L":*?\"<>|", s[i]) ? '_' : s[i];
    }
    clean[k] = 0;
    if (!k) return FALSE;
    ShJoinPath(Out, Chars, Base, clean);
    return TRUE;
}

/* the data after a drop: the header, the list (meta data), then the folders and files */
static VOID DndReceive(PCWSTR Base, BOOLEAN Files, PULONG Count)
{
    *Count = 0;
    PUCHAR chunk = ExAllocatePoolZero(NonPagedPool, DND_CHUNK, 'dDaG');
    PCHAR fmt = ExAllocatePoolZero(NonPagedPool, DND_CHUNK, 'dDaG');
    PCHAR name = ExAllocatePoolZero(NonPagedPool, 1024, 'dDaG');
    PUCHAR sum = ExAllocatePoolZero(NonPagedPool, 64, 'dDaG');
    if (!chunk || !fmt || !name || !sum) goto done;
    ULONG msg, parms;
    LONG rc = DndNext(&msg, &parms);
    if (rc < 0 || msg != DND_HOST_SND_DATA_HDR) { DbgPrint("GuestAdditions: drop: expected the data header, got %u (%d)\n", msg, rc); goto done; }
    VBOX_HGCM_ARG h[12] = { VBOX_U32(0), VBOX_U32(0), VBOX_U32(0), VBOX_U64(0), VBOX_U32(0), VBOX_BUF(fmt, DND_CHUNK, 2), VBOX_U32(0),
                            VBOX_U64(0), VBOX_U32(0), VBOX_U32(0), VBOX_BUF(sum, 64, 2), VBOX_U32(0) };
    rc = VBoxHgcmCall(DndClient, DND_HOST_SND_DATA_HDR, h, 12, 10000);
    if (rc < 0) goto done;
    ULONG cbMeta = (ULONG)h[4].Value;
    ULONGLONG objects = h[7].Value;
    /* the meta data: the list of what's coming, or the text itself */
    PCHAR meta = ExAllocatePoolZero(NonPagedPool, cbMeta + 1, 'dDaG');
    if (!meta) goto done;
    ULONG got = 0;
    while (got < cbMeta) {
        ULONG want = MIN(cbMeta - got, (ULONG)DND_CHUNK);
        VBOX_HGCM_ARG d[5] = { VBOX_U32(0), VBOX_BUF(meta + got, want, 2), VBOX_U32(0), VBOX_BUF(sum, 64, 2), VBOX_U32(0) };
        rc = VBoxHgcmCall(DndClient, DND_HOST_SND_DATA, d, 5, 30000);
        if (rc < 0 || !d[2].Value) break;
        got += (ULONG)d[2].Value;
    }
    meta[got] = 0;
    if (!Files) {
        /* dropped text: onto the clipboard, ready to paste where it's wanted */
        ULONG n = got;
        while (n && !meta[n - 1]) n--;
        ShSetClipboardText(meta, n);
        ShNotify("Text dropped", "The text you dragged in is on the clipboard: paste it with Ctrl+V.");
        ExFreePool(meta);
        *Count = 1;
        goto done;
    }
    ExFreePool(meta);
    /* the folders and files themselves */
    HANDLE file = NULL;
    ULONGLONG left = 0;
    while (objects) {
        rc = DndNext(&msg, &parms);
        if (rc < 0) break;
        WCHAR path[260];
        static WCHAR cur[260];
        if (msg == DND_HOST_SND_DIR) {
            VBOX_HGCM_ARG d[4] = { VBOX_U32(0), VBOX_BUF(name, 1024, 2), VBOX_U32(1024), VBOX_U32(0) };
            rc = VBoxHgcmCall(DndClient, msg, d, 4, 10000);
            if (rc < 0) break;
            if (DndPath(Base, name, (ULONG)MIN(d[2].Value, 1023ull), path, ARRAYSIZE(path))) {
                HANDLE hd;
                if (NT_SUCCESS(ZwCreateFile(&hd, path, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(hd);
            }
            objects--;
        } else if (msg == DND_HOST_SND_FILE_HDR) {
            VBOX_HGCM_ARG d[6] = { VBOX_U32(0), VBOX_BUF(name, 1024, 2), VBOX_U32(1024), VBOX_U32(0), VBOX_U32(0), VBOX_U64(0) };
            rc = VBoxHgcmCall(DndClient, msg, d, 6, 10000);
            if (rc < 0) break;
            if (file) { ZwClose(file); file = NULL; SecCheckNewFile(cur); }
            left = d[5].Value;
            if (DndPath(Base, name, (ULONG)MIN(d[2].Value, 1023ull), path, ARRAYSIZE(path))) {
                if (!NT_SUCCESS(ZwCreateFile(&file, path, FILE_OVERWRITE_IF, FILE_NON_DIRECTORY_FILE, 0, NULL))) file = NULL;
                else { (*Count)++; wcscpy(cur, path); }
            }
            if (!left) { if (file) { ZwClose(file); file = NULL; SecCheckNewFile(cur); } objects--; }
        } else if (msg == DND_HOST_SND_FILE_DATA) {
            VBOX_HGCM_ARG d[5] = { VBOX_U32(0), VBOX_BUF(chunk, DND_CHUNK, 2), VBOX_U32(0), VBOX_BUF(sum, 64, 2), VBOX_U32(0) };
            rc = VBoxHgcmCall(DndClient, msg, d, 5, 30000);
            if (rc < 0) break;
            ULONG n = (ULONG)MIN(d[2].Value, (ULONGLONG)DND_CHUNK);
            if (file && n) { ULONG w; ZwWriteFile(file, chunk, n, NULL, &w); }
            left = left > n ? left - n : 0;
            /* a whole file has arrived: real-time protection looks at it */
            if (!left) { if (file) { ZwClose(file); file = NULL; SecCheckNewFile(cur); } objects--; }
        } else if (msg == DND_HOST_CANCEL) {
            VBOX_HGCM_ARG d[1] = { VBOX_U32(0) };
            VBoxHgcmCall(DndClient, msg, d, 1, 10000);
            break;
        } else {
            DbgPrint("GuestAdditions: drop: unexpected message %u\n", msg);
            break;
        }
    }
    if (file) ZwClose(file);
done:
    if (chunk) ExFreePool(chunk);
    if (fmt) ExFreePool(fmt);
    if (name) ExFreePool(name);
    if (sum) ExFreePool(sum);
}

static VOID DndRefresh(PVOID Ctx) { UNREFERENCED_PARAMETER(Ctx); ShFilesChanged(); ExplorerRefresh(); }

static VOID DndThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    for (;;) {
        if (!DndClient) {
            if (!NT_SUCCESS(VBoxHgcmConnect("VBoxDragAndDropSvc", &DndClient))) { DndClient = 0; KeSleepMs(30000); continue; }
            VBOX_HGCM_ARG c[3] = { VBOX_U32(0), VBOX_U32(3), VBOX_U32(0) };
            LONG rc = VBoxHgcmCall(DndClient, DND_FN_CONNECT, c, 3, 10000);
            VBOX_HGCM_ARG f[2] = { VBOX_U64(0), VBOX_U64(1ULL << 63) };
            VBoxHgcmCall(DndClient, DND_FN_REPORT_FEATURES, f, 2, 10000);
            DbgPrint("GuestAdditions: drag and drop ready (rc %d)\n", rc);
        }
        ULONG msg, parms, x = 0, y = 0;
        LONG rc = DndNext(&msg, &parms);
        if (rc < 0) {
            DbgPrint("GuestAdditions: drag and drop wait failed (%d)\n", rc);
            VBoxHgcmDisconnect(DndClient);
            DndClient = 0;
            DndOver = FALSE;
            KeSleepMs(5000);
            continue;
        }
        switch (msg) {
        case DND_HOST_ENTER:
        case DND_HOST_MOVE: {
            ULONG all = 0;
            if (DndAction(msg, &x, &y, &all) < 0) break;
            CHAR f[64];
            BOOLEAN files;
            BOOLEAN ok = msg == DND_HOST_MOVE ? DndOver : DndPickFormat(f, sizeof(f), &files);
            DndOver = ok;
            if (msg == DND_HOST_MOVE || msg == DND_HOST_ENTER) { DndX = (LONG)x; DndY = (LONG)y; }
            DndAck(ok ? DND_ACTION_COPY : DND_ACTION_IGNORE);
            break;
        }
        case DND_HOST_LEAVE: {
            VBOX_HGCM_ARG d[1] = { VBOX_U32(0) };
            VBoxHgcmCall(DndClient, msg, d, 1, 10000);
            DndOver = FALSE;
            break;
        }
        case DND_HOST_CANCEL: {
            VBOX_HGCM_ARG d[1] = { VBOX_U32(0) };
            VBoxHgcmCall(DndClient, msg, d, 1, 10000);
            DndOver = FALSE;
            break;
        }
        case DND_HOST_DROPPED: {
            if (DndAction(msg, &x, &y, NULL) < 0) break;
            DndOver = FALSE;
            CHAR fmt[64];
            BOOLEAN files = FALSE;
            WCHAR base[260];
            if (!DndPickFormat(fmt, sizeof(fmt), &files) || !DndTarget((LONG)x, (LONG)y, base, ARRAYSIZE(base))) {
                DndAck(DND_ACTION_IGNORE);
                break;
            }
            DbgPrint("GuestAdditions: drop at %u,%u as %s into %S\n", x, y, fmt, base);
            VBOX_HGCM_ARG r[3] = { VBOX_U32(0), VBOX_BUF(fmt, (ULONG)strlen(fmt) + 1, 1), VBOX_U32((ULONG)strlen(fmt) + 1) };
            if (VBoxHgcmCall(DndClient, DND_FN_HG_REQ_DATA, r, 3, 10000) < 0) break;
            ULONG count = 0;
            DndReceive(base, files, &count);
            if (files) {
                CHAR m[200], b8[120];
                ShUtf16ToUtf8(b8, sizeof(b8), ShLeafName(base), (ULONG)wcslen(ShLeafName(base)));
                _snprintf(m, sizeof(m), "%u item%s copied to %s.", count, count == 1 ? "" : "s", b8);
                ShNotify("Dropped from your computer", m);
                ShRunOnDesktop(DndRefresh, NULL);
            }
            break;
        }
        default: {
            /* something we don't take part in (guest-to-host requests): answer it empty */
            DbgPrint("GuestAdditions: drag and drop message %u (%u parameters) skipped\n", msg, parms);
            KeSleepMs(50);
            break;
        }
        }
    }
}

/* ================================================================ starting */
static BOOLEAN GaStarted;
ULONG GaSharedFolders;

BOOLEAN GaStart(VOID)
{
    if (GaStarted) return TRUE;
    if (!VBoxHgcmAvailable()) return FALSE;
    GaStarted = TRUE;
    GaSharedFolders = VBoxSfMountAll();
    PsCreateSystemThread(NULL, ClipThread, NULL, 9, "GA Clipboard");
    PsCreateSystemThread(NULL, ClipWatchThread, NULL, 8, "GA ClipWatch");
    PsCreateSystemThread(NULL, DndThread, NULL, 9, "GA DragDrop");
    DbgPrint("GuestAdditions: started (%u shared folders)\n", GaSharedFolders);
    return TRUE;
}
