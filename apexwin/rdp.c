/*
 * rdp.c - Remote Desktop (ApexOS Enterprise, Milestone 38): see and use another ApexOS Enterprise
 * computer's desktop over the network, like Windows' Remote Desktop Connection.
 *
 *   the host     "Allow remote connections to this computer" (in Remote Desktop Connection,
 *                kept in C:\ApexOS\rdp.ini) listens on TCP port 3390. Someone who signs in with
 *                an account on this computer and its password sees this desktop, and their
 *                pointer and keys work it. One person at a time.
 *   the client   Remote Desktop Connection: the computer's name or address, a user name and
 *                a password; then the other desktop, scaled to the window, with a bar along
 *                the top to disconnect or switch scaling off.
 *
 * The Apex Remote Desktop Protocol, over TCP:
 *   client: "ARDP/1 user|password\n"
 *   server: "+OK <width> <height> <computer name>\n"  or  "-ERR <why>\n"
 * then 16-byte messages each way (little-endian):
 *   server: 'T' tile:  type, enc, x, y, w, h, 0, length (u32)   then length bytes of the tile,
 *                      RGB565 pixels packed like PackBits on 16-bit units (enc 1) or raw (enc 0)
 *           'F' frame: type, 0, pointer x, pointer y ...       the end of a frame
 *   client: 'A'        a frame was drawn: the next one may come (flow control)
 *           'M'        type, 0, x, y, buttons, wheel           the pointer
 *           'K'        type, 0, scan code, flags (1 E0, 2 up)  a key
 * Only the parts of the screen that changed since the last frame are sent, in 64 x 32 tiles.
 * Nothing is encrypted: it's for a company's own network.
 */
#include "shell.h"

SHWINDOW RdpWindow;

#pragma pack(push, 1)
typedef struct { UCHAR Type, Enc; USHORT X, Y, W, H, Pad; ULONG Length; } RDP_MSG;
#pragma pack(pop)
typedef char RDP_MSG_SIZE_CHECK[sizeof(RDP_MSG) == 16 ? 1 : -1];
typedef struct { LONG x, y; } RPOINT;

#define TILE_W 64
#define TILE_H 32

static ULONG Ink = RGB(24, 32, 44), Grey = RGB(96, 110, 126), Line = RGB(214, 220, 228);

/* ================================================================ both: exact reads */
static BOOLEAN RecvAll(PNET_SOCKET k, PVOID Out, ULONG Length, ULONG TimeoutMs)
{
    PUCHAR p = Out;
    while (Length) {
        ULONG got = 0;
        if (!NT_SUCCESS(NetTcpRecv(k, p, Length, &got, TimeoutMs)) || !got) return FALSE;
        p += got;
        Length -= got;
    }
    return TRUE;
}

static BOOLEAN RecvLine(PNET_SOCKET k, PCHAR Out, ULONG Size, ULONG TimeoutMs)
{
    ULONG n = 0;
    for (;;) {
        CHAR c;
        if (!RecvAll(k, &c, 1, TimeoutMs)) return FALSE;
        if (c == '\n') break;
        if (c != '\r' && n + 1 < Size) Out[n++] = c;
    }
    Out[n] = 0;
    return TRUE;
}

static BOOLEAN SendAll(PNET_SOCKET k, const VOID *Data, ULONG Length) { return NT_SUCCESS(NetTcpSend(k, Data, Length, 10000)); }

static PCSTR IpText(ULONG a, PCHAR b)
{
    _snprintf(b, 16, "%u.%u.%u.%u", (a >> 24) & 255, (a >> 16) & 255, (a >> 8) & 255, a & 255);
    return b;
}

/* ================================================================ the host */
static BOOLEAN HostWanted, HostRunning;
static volatile BOOLEAN HostSession;            /* someone is connected */
static CHAR HostWho[96];                        /* "admin from 10.0.2.15" */
static CHAR HostError[120];
static volatile BOOLEAN HostDirty;

/* the remote user's input, for the shell's thread (one writer, one reader) */
typedef struct { UCHAR Type; USHORT A, B, Buttons; SHORT C; } RDP_INPUT;
static RDP_INPUT InQueue[256];
static volatile ULONG InHead, InTail;

static VOID LoadHostSetting(VOID)
{
    PCHAR d;
    ULONG n;
    HostWanted = FALSE;
    if (!NT_SUCCESS(IoReadWholeFile(L"C:\\ApexOS\\rdp.ini", (PVOID *)&d, &n))) return;
    for (ULONG i = 0; i + 9 < n; i++) if ((i == 0 || d[i - 1] == '\n') && !_strnicmp(d + i, "Enabled=1", 9)) HostWanted = TRUE;
    ExFreePool(d);
}

static VOID SaveHostSetting(VOID)
{
    CHAR t[64];
    int n = _snprintf(t, sizeof(t), "[RemoteDesktop]\r\nEnabled=%u\r\n", HostWanted ? 1 : 0);
    IoWriteWholeFile(L"C:\\ApexOS\\rdp.ini", t, (ULONG)n);
}

/* RGB565 tile of the screen; TRUE if it differs from what was sent */
static BOOLEAN GrabTile(PSURFACE Scr, PUSHORT Prev, LONG x0, LONG y0, LONG w, LONG h, PUSHORT Out)
{
    BOOLEAN changed = FALSE;
    for (LONG y = 0; y < h; y++) {
        PULONG row = Scr->Bits + (y0 + y) * Scr->Stride + x0;
        PUSHORT prev = Prev + (y0 + y) * Scr->Width + x0;
        PUSHORT out = Out + y * w;
        for (LONG x = 0; x < w; x++) {
            ULONG c = row[x];
            USHORT v = (USHORT)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
            out[x] = v;
            if (prev[x] != v) { changed = TRUE; prev[x] = v; }
        }
    }
    return changed;
}

/* PackBits on 16-bit pixels: a byte n, then 0..127: n+1 pixels follow; 128..255: one pixel, n-125 times */
static ULONG Pack(const USHORT *In, ULONG Count, PUCHAR Out)
{
    ULONG o = 0, i = 0;
    while (i < Count) {
        ULONG run = 1;
        while (i + run < Count && run < 130 && In[i + run] == In[i]) run++;
        if (run >= 3) {
            Out[o++] = (UCHAR)(run + 125);
            memcpy(Out + o, &In[i], 2); o += 2;
            i += run;
            continue;
        }
        ULONG lit = 0;
        while (i + lit < Count && lit < 128) {
            if (i + lit + 2 < Count && In[i + lit] == In[i + lit + 1] && In[i + lit] == In[i + lit + 2]) break;
            lit++;
        }
        Out[o++] = (UCHAR)(lit - 1);
        memcpy(Out + o, &In[i], lit * 2); o += lit * 2;
        i += lit;
    }
    return o;
}

static BOOLEAN SignIn(PCSTR User, PCSTR Password)
{
    if (!ShAccountCount) return TRUE;           /* running from the disc: no accounts to check */
    int i = ShFindAccount(User);
    if (i < 0) return FALSE;
    if (!ShAccountHasPassword(i)) return FALSE; /* like Windows: an account without a password can't sign in remotely */
    return ShCheckPassword(i, Password);
}

static VOID HostSessionRun(PNET_SOCKET k, ULONG From)
{
    CHAR l[200], ip[16];
    if (!RecvLine(k, l, sizeof(l), 10000) || _strnicmp(l, "ARDP/1 ", 7)) return;
    PCHAR user = l + 7, bar = strchr(user, '|');
    PCSTR pw = "";
    if (bar) { *bar = 0; pw = bar + 1; }
    if (HostSession) { CHAR e[] = "-ERR Someone else is already connected to this computer.\n"; SendAll(k, e, sizeof(e) - 1); return; }
    if (!SignIn(user, pw)) {
        CHAR e[] = "-ERR The user name or password is incorrect, or the account has no password.\n";
        SendAll(k, e, sizeof(e) - 1);
        DbgPrint("Remote Desktop: sign-in refused for \"%s\" from %s\n", user, IpText(From, ip));
        return;
    }
    PSURFACE scr = Apxw.Back;
    LONG W = scr->Width, H = scr->Height;
    /* from this computer itself: shown, but not worked (its own pointer and keys would go round and round) */
    NET_CONFIG nc;
    NetQueryConfig(&nc);
    BOOLEAN self = (From >> 24) == 127 || (nc.Configured && From == nc.Address);
    _snprintf(HostWho, sizeof(HostWho), "%s from %s%s", user, IpText(From, ip), self ? " (this computer: view only)" : "");
    int n = _snprintf(l, sizeof(l), "+OK %d %d %s%s\n", W, H, ShComputerName[0] ? ShComputerName : "APEXOS-PC", self ? " (view only)" : "");
    if (!SendAll(k, l, (ULONG)n)) return;
    HostSession = TRUE;
    HostDirty = TRUE;
    DbgPrint("Remote Desktop: %s connected\n", HostWho);
    PUSHORT prev = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)W * H * 2, 'pdRH');
    PUSHORT tile = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 2, 'pdRH');
    PUCHAR packed = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 3 + 16, 'pdRH');
    if (prev && tile && packed) {
        memset(prev, 0xA5, (SIZE_T)W * H * 2);                  /* differs from everything: the first frame is all of it */
        BOOLEAN acked = TRUE;
        ULONGLONG lastFrame = 0;
        for (;;) {
            BOOLEAN gone = FALSE;
            while (NetTcpReadable(k)) {
                RDP_MSG m;
                if (!RecvAll(k, &m, sizeof(m), 5000)) { gone = TRUE; break; }
                if (m.Type == 'A') acked = TRUE;
                else if ((m.Type == 'M' || m.Type == 'K') && !self && (InHead + 1) % ARRAYSIZE(InQueue) != InTail) {
                    /* 'M': X, Y the pointer, W the buttons, H the wheel; 'K': X the scan code, Y the flags */
                    InQueue[InHead] = (RDP_INPUT){ m.Type, m.X, m.Y, m.W, (SHORT)m.H };
                    InHead = (InHead + 1) % ARRAYSIZE(InQueue);
                }
            }
            if (gone || NetTcpStatus(k) != STATUS_SUCCESS) break;
            if (!HostWanted) break;                              /* turned off while connected */
            if (Apxw.Back != scr || scr->Width != W || scr->Height != H) break;   /* the screen changed size: connect again */
            ULONGLONG now = KeQueryTickCount();
            if (!acked || now - lastFrame < 60) { KeSleepMs(10); continue; }
            lastFrame = now;
            BOOLEAN ok = TRUE;
            for (LONG ty = 0; ty < H && ok; ty += TILE_H)
                for (LONG tx = 0; tx < W && ok; tx += TILE_W) {
                    LONG tw = MIN(TILE_W, W - tx), th = MIN(TILE_H, H - ty);
                    if (!GrabTile(scr, prev, tx, ty, tw, th, tile)) continue;
                    ULONG plen = Pack(tile, (ULONG)(tw * th), packed);
                    BOOLEAN raw = plen >= (ULONG)(tw * th * 2);
                    RDP_MSG m = { 'T', (UCHAR)(raw ? 0 : 1), (USHORT)tx, (USHORT)ty, (USHORT)tw, (USHORT)th, 0, raw ? (ULONG)(tw * th * 2) : plen };
                    ok = SendAll(k, &m, sizeof(m)) && SendAll(k, raw ? (PVOID)tile : (PVOID)packed, m.Length);
                }
            RDP_MSG f = { 'F', 0, (USHORT)ShMouseX, (USHORT)ShMouseY, 0, 0, 0, 0 };
            if (!ok || !SendAll(k, &f, sizeof(f))) break;
            acked = FALSE;
        }
    }
    if (prev) ExFreePool(prev);
    if (tile) ExFreePool(tile);
    if (packed) ExFreePool(packed);
    DbgPrint("Remote Desktop: %s disconnected\n", HostWho);
    HostSession = FALSE;
    HostDirty = TRUE;
}

static VOID HostSessionThread(PVOID Ctx)
{
    PNET_SOCKET k = Ctx;
    ULONG from = 0;
    USHORT lp, rp;
    ULONG li;
    NetTcpEndpoints(k, &li, &lp, &from, &rp);
    HostSessionRun(k, from);
    NetTcpClose(k);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID HostListener(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    PNET_LISTENER ls;
    NTSTATUS st = NetTcpListen(RDP_PORT, &ls);
    if (!NT_SUCCESS(st)) {
        _snprintf(HostError, sizeof(HostError), "Port %u couldn't be opened (%08X).", RDP_PORT, st);
        HostRunning = FALSE;
        HostDirty = TRUE;
        PsTerminateSystemThread(st);
    }
    HostError[0] = 0;
    DbgPrint("Remote Desktop: listening on port %u\n", RDP_PORT);
    HostDirty = TRUE;
    while (HostWanted) {
        PNET_SOCKET k;
        ULONG from = 0;
        if (!NT_SUCCESS(NetTcpAccept(ls, 500, &k, &from))) continue;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, HostSessionThread, k, 9, "RdpSession"))) NetTcpClose(k);
    }
    NetTcpStopListening(ls);
    DbgPrint("Remote Desktop: stopped listening\n");
    HostRunning = FALSE;
    HostDirty = TRUE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID HostApply(VOID)
{
    if (!ShEditionHas(FEAT_ENTERPRISE)) return;
    if (HostWanted && !HostRunning) {
        HostRunning = TRUE;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, HostListener, NULL, 9, "RdpListener"))) HostRunning = FALSE;
    }
    HostDirty = TRUE;
}

VOID RdpStartHost(VOID)
{
    if (!ShEditionHas(FEAT_ENTERPRISE)) return;
    LoadHostSetting();
    HostApply();
}

BOOLEAN RdpPumpInput(VOID)
{
    BOOLEAN any = FALSE;
    while (InTail != InHead) {
        RDP_INPUT in = InQueue[InTail];
        InTail = (InTail + 1) % ARRAYSIZE(InQueue);
        any = TRUE;
        if (in.Type == 'M') ShInjectMouse(in.A, in.B, in.Buttons, in.C);
        else if (in.Type == 'K') ShInjectKey(in.A, (in.B & 1) != 0, (in.B & 2) != 0);
    }
    return any;
}

/* ================================================================ the client */
typedef struct { UCHAR Type; USHORT A, B, C; SHORT D; } RDP_OUT;
static struct {
    SH_EDIT Edit[3];                    /* computer, user, password */
    int Focus;
    volatile BOOLEAN Busy, Connected, Dirty, Stop;
    CHAR Status[200];
    ULONG StatusColor;
    CHAR Host[96];
    PSURFACE Remote;                    /* the other desktop, its own size */
    LONG RW, RH;
    volatile LONG PointerX, PointerY;
    volatile ULONG Frames;
    RDP_OUT Out[256];
    volatile ULONG OutHead, OutTail;
    BOOLEAN Fit;                        /* scaled to the window (or 1:1, scrolled to the pointer) */
    ULONG Buttons;
    ULONGLONG LastMove;
} C;

enum { R_EDIT = EL_FIRST, R_CONNECT = EL_FIRST + 3, R_ALLOW, R_DISCONNECT, R_FIT, R_VIEW };

static VOID SetStatus(ULONG Color, PCSTR Format, ...)
{
    va_list ap;
    va_start(ap, Format);
    _vsnprintf(C.Status, sizeof(C.Status), Format, ap);
    va_end(ap);
    C.StatusColor = Color;
    C.Dirty = TRUE;
}

static VOID Queue(UCHAR Type, USHORT A, USHORT B, USHORT Cc, SHORT D)
{
    ULONG next = (C.OutHead + 1) % ARRAYSIZE(C.Out);
    if (next == C.OutTail) return;                               /* full: dropped (the next move says where it is) */
    C.Out[C.OutHead] = (RDP_OUT){ Type, A, B, Cc, D };
    C.OutHead = next;
}

static VOID Unpack(PUCHAR In, ULONG Length, PUSHORT Out, ULONG Count)
{
    ULONG i = 0, o = 0;
    while (i < Length && o < Count) {
        UCHAR n = In[i++];
        if (n >= 128) {
            if (i + 2 > Length) break;
            USHORT v;
            memcpy(&v, In + i, 2);
            i += 2;
            for (ULONG k = 0; k < (ULONG)n - 125 && o < Count; k++) Out[o++] = v;
        } else {
            ULONG k = (ULONG)n + 1;
            if (i + k * 2 > Length) break;
            memcpy(Out + o, In + i, MIN(k, Count - o) * 2);
            i += k * 2;
            o += k;
        }
    }
}

static VOID ClientThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    ULONG addr = 0;
    PNET_SOCKET k = NULL;
    /* "name" or "name:port" */
    CHAR host[96];
    USHORT port = RDP_PORT;
    strncpy(host, C.Edit[0].Text, sizeof(host) - 1);
    host[sizeof(host) - 1] = 0;
    PCHAR colon = strchr(host, ':');
    if (colon) {
        ULONG v = 0;
        for (PCSTR q = colon + 1; *q >= '0' && *q <= '9'; q++) v = v * 10 + (ULONG)(*q - '0');
        if (v && v < 65536) port = (USHORT)v;
        *colon = 0;
    }
    NTSTATUS st = NetResolve(host, &addr, 5000);
    if (!NT_SUCCESS(st)) { SetStatus(RGB(190, 60, 40), "\"%s\" couldn't be found on the network.", host); goto done; }
    st = NetTcpConnect(addr, port, 6000, &k);
    if (!NT_SUCCESS(st)) {
        SetStatus(RGB(190, 60, 40), "Remote Desktop can't connect to %s: remote connections may be off there, or it isn't on.", C.Edit[0].Text);
        k = NULL;
        goto done;
    }
    CHAR l[300];
    int n = _snprintf(l, sizeof(l), "ARDP/1 %s|%s\n", C.Edit[1].Text, C.Edit[2].Text);
    if (!SendAll(k, l, (ULONG)n) || !RecvLine(k, l, sizeof(l), 10000)) { SetStatus(RGB(190, 60, 40), "The other computer didn't answer."); goto done; }
    if (strncmp(l, "+OK ", 4)) { SetStatus(RGB(190, 60, 40), "%s", l[0] == '-' ? l + 5 : "The other computer isn't running Remote Desktop."); goto done; }
    LONG rw = 0, rh = 0;
    PCSTR p = l + 4;
    while (*p >= '0' && *p <= '9') rw = rw * 10 + (*p++ - '0');
    while (*p == ' ') p++;
    while (*p >= '0' && *p <= '9') rh = rh * 10 + (*p++ - '0');
    while (*p == ' ') p++;
    strncpy(C.Host, *p ? p : C.Edit[0].Text, sizeof(C.Host) - 1);
    if (rw < 64 || rh < 64 || rw > 4096 || rh > 4096) { SetStatus(RGB(190, 60, 40), "The other computer's screen size doesn't make sense."); goto done; }
    PSURFACE surf = GdiCreateSurface(rw, rh);
    PUSHORT px = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 2, 'pdRC');
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 3 + 16, 'pdRC');
    if (!surf || !px || !buf) {
        SetStatus(RGB(190, 60, 40), "There isn't enough memory to show the other desktop.");
        if (surf) GdiFreeSurface(surf);
        if (px) ExFreePool(px);
        if (buf) ExFreePool(buf);
        goto done;
    }
    GdiFillRect(surf, MakeRect(0, 0, rw, rh), RGB(0, 0, 0));
    C.RW = rw; C.RH = rh;
    C.Remote = surf;
    C.Frames = 0;
    C.Connected = TRUE;
    C.Busy = FALSE;
    SetStatus(RGB(30, 130, 60), "Connected to %s.", C.Host);
    DbgPrint("Remote Desktop Connection: connected to %s (%dx%d)\n", C.Host, rw, rh);
    while (!C.Stop) {
        /* what the user did, out */
        BOOLEAN sent = FALSE;
        while (C.OutTail != C.OutHead) {
            RDP_OUT o = C.Out[C.OutTail];
            C.OutTail = (C.OutTail + 1) % ARRAYSIZE(C.Out);
            RDP_MSG m = { o.Type, 0, o.A, o.B, o.C, (USHORT)o.D, 0, 0 };
            if (!SendAll(k, &m, sizeof(m))) { C.Stop = TRUE; break; }
            sent = TRUE;
        }
        if (C.Stop) break;
        if (!NetTcpReadable(k)) {
            if (NetTcpStatus(k) != STATUS_SUCCESS) break;
            if (!sent) KeSleepMs(5);
            continue;
        }
        RDP_MSG m;
        if (!RecvAll(k, &m, sizeof(m), 10000)) break;
        if (m.Type == 'T') {
            if (m.Length > TILE_W * TILE_H * 3 || m.W > TILE_W || m.H > TILE_H || !RecvAll(k, buf, m.Length, 10000)) break;
            ULONG cnt = (ULONG)m.W * m.H;
            if (m.Enc) Unpack(buf, m.Length, px, cnt); else memcpy(px, buf, MIN(m.Length, cnt * 2));
            for (ULONG y = 0; y < m.H && m.Y + y < (ULONG)rh; y++) {
                PULONG row = surf->Bits + (m.Y + y) * surf->Stride + m.X;
                for (ULONG x = 0; x < m.W && m.X + x < (ULONG)rw; x++) {
                    USHORT v = px[y * m.W + x];
                    ULONG r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
                    row[x] = 0xFF000000 | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
                }
            }
        } else if (m.Type == 'F') {
            C.PointerX = m.X;
            C.PointerY = m.Y;
            C.Frames++;
            C.Dirty = TRUE;
            RDP_MSG a = { 'A', 0, 0, 0, 0, 0, 0, 0 };
            if (!SendAll(k, &a, sizeof(a))) break;
        } else break;
    }
    C.Connected = FALSE;
    C.Remote = NULL;
    KeSleepMs(100);                                              /* the window stops drawing it first */
    GdiFreeSurface(surf);
    ExFreePool(px);
    ExFreePool(buf);
    if (!C.Stop) SetStatus(RGB(190, 60, 40), "The connection to %s ended.", C.Host);
    else SetStatus(Grey, "Disconnected from %s.", C.Host);
    DbgPrint("Remote Desktop Connection: disconnected\n");
done:
    if (k) NetTcpClose(k);
    C.Busy = FALSE;
    C.Connected = FALSE;
    C.Dirty = TRUE;
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID Connect(VOID)
{
    if (C.Busy || C.Connected) return;
    if (!C.Edit[0].Text[0]) { C.Focus = 0; SetStatus(RGB(190, 60, 40), "Type the computer's name or address."); return; }
    if (!C.Edit[1].Text[0]) { C.Focus = 1; SetStatus(RGB(190, 60, 40), "Type the name of an account on that computer."); return; }
    C.Busy = TRUE;
    C.Stop = FALSE;
    C.OutHead = C.OutTail = 0;
    SetStatus(Grey, "Connecting to %s...", C.Edit[0].Text);
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, ClientThread, NULL, 9, "RdpClient"))) { C.Busy = FALSE; SetStatus(RGB(190, 60, 40), "Remote Desktop couldn't start."); }
}

/* ---------------------------------------------------------------- the window */
#define BAR 30
static RECT EditRect(RECT c, int i) { return MakeRect(c.left + 150, c.top + 112 + i * 44, 300, 26); }
static RECT ConnectBtn(RECT c) { return MakeRect(c.left + 150, c.top + 250, 120, 30); }
static RECT AllowRect(RECT c) { return MakeRect(c.left + 30, c.top + 352, 420, 22); }
static RECT DiscBtn(RECT c) { return MakeRect(c.right - 116, c.top + 3, 110, BAR - 6); }
static RECT FitBtn(RECT c) { return MakeRect(c.right - 232, c.top + 3, 110, BAR - 6); }

/* where the other desktop is drawn, and how it maps */
static RECT ViewRect(RECT c)
{
    RECT a = { c.left, c.top + BAR, c.right, c.bottom };
    if (!C.RW || !C.RH) return a;
    LONG aw = a.right - a.left, ah = a.bottom - a.top;
    if (!C.Fit) return MakeRect(a.left, a.top, MIN(aw, C.RW), MIN(ah, C.RH));
    LONG w = aw, h = (LONG)((LONGLONG)aw * C.RH / C.RW);
    if (h > ah) { h = ah; w = (LONG)((LONGLONG)ah * C.RW / C.RH); }
    return MakeRect(a.left + (aw - w) / 2, a.top + (ah - h) / 2, w, h);
}
/* 1:1: the part of the other desktop shown, kept around its pointer */
static RPOINT Origin(RECT v)
{
    RPOINT o = { 0, 0 };
    if (C.Fit) return o;
    LONG vw = v.right - v.left, vh = v.bottom - v.top;
    o.x = CLAMP(C.PointerX - vw / 2, 0, MAX(C.RW - vw, 0));
    o.y = CLAMP(C.PointerY - vh / 2, 0, MAX(C.RH - vh, 0));
    return o;
}

static VOID RdpPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    if (C.Connected && C.Remote) {
        GdiFillRect(s, c, RGB(0, 0, 0));
        RECT v = ViewRect(c);
        RPOINT o = Origin(v);
        if (C.Fit) GdiStretchSurface(s, v, C.Remote, MakeRect(0, 0, C.RW, C.RH), 0);
        else {
            RECT clip = s->Clip, vc;
            if (IntersectRect(&vc, &clip, &v)) { GdiSetClip(s, &vc); GdiBlit(s, v.left - o.x, v.top - o.y, C.Remote); GdiSetClip(s, &clip); }
        }
        /* the other computer's pointer: a small arrow */
        LONG px = v.left + (C.Fit ? (LONG)((LONGLONG)C.PointerX * (v.right - v.left) / C.RW) : C.PointerX - o.x);
        LONG py = v.top + (C.Fit ? (LONG)((LONGLONG)C.PointerY * (v.bottom - v.top) / C.RH) : C.PointerY - o.y);
        for (LONG i = 0; i < 12; i++) {
            GdiFillRect(s, MakeRect(px, py + i, i / 2 + 1, 1), RGB(255, 255, 255));
            GdiFillRect(s, MakeRect(px + i / 2 + 1, py + i, 1, 1), RGB(0, 0, 0));
        }
        GdiFillRect(s, MakeRect(px - 1, py, 1, 12), RGB(0, 0, 0));
        /* the connection bar */
        RECT bar = MakeRect(c.left, c.top, c.right - c.left, BAR);
        GdiGradientRect(s, bar, RGB(60, 70, 96), RGB(38, 44, 62));
        CHAR t[160];
        _snprintf(t, sizeof(t), "%s  -  %ld x %ld", C.Host, C.RW, C.RH);
        FontDrawFit(s, Apxw.FontUiBold, c.left + 12, c.top + 20, t, RGB(255, 255, 255), c.right - c.left - 260);
        ShDrawButton(s, FitBtn(c), C.Fit ? "Actual size" : "Fit window", w->Hot == R_FIT, w->Pressed == R_FIT);
        ShDrawButton(s, DiscBtn(c), "Disconnect", w->Hot == R_DISCONNECT, w->Pressed == R_DISCONNECT);
        return;
    }
    GdiFillRect(s, c, RGB(255, 255, 255));
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, 78), RGB(36, 74, 140), RGB(22, 48, 98));
    if (ShIcons.Rdp) GdiDrawImageScaled(s, ShIcons.Rdp, MakeRect(c.left + 20, c.top + 15, 48, 48), 255);
    FontDraw(s, Apxw.FontUi, c.left + 82, c.top + 32, "Remote Desktop", RGB(200, 220, 250));
    FontDraw(s, Apxw.FontDisplay, c.left + 82, c.top + 66, "Connection", RGB(255, 255, 255));
    static const PCSTR labels[3] = { "Computer:", "User name:", "Password:" };
    for (int i = 0; i < 3; i++) {
        RECT r = EditRect(c, i);
        FontDraw(s, Apxw.FontUi, c.left + 30, r.top + 18, labels[i], Ink);
        ShEditPaint(s, r, &C.Edit[i], C.Focus == i && !C.Busy, ((ShTicks() / 530) & 1) == 0);
    }
    FontDraw(s, Apxw.FontSmall, c.left + 150, EditRect(c, 0).top - 6, "A name or address, like 192.168.1.20 (and :port if it isn't 3390)", Grey);
    ShDrawButton(s, ConnectBtn(c), C.Busy ? "Connecting..." : "Connect", w->Hot == R_CONNECT, w->Pressed == R_CONNECT);
    /* this computer: may others connect to it? */
    GdiFillRect(s, MakeRect(c.left + 30, c.top + 306, c.right - c.left - 60, 1), Line);
    FontDraw(s, Apxw.FontUiBold, c.left + 30, c.top + 336, "This computer", Ink);
    RECT al = AllowRect(c);
    ShDrawCheckbox(s, al.left, al.top + 3, HostWanted, w->Hot == R_ALLOW);
    FontDraw(s, Apxw.FontUi, al.left + 22, al.top + 16, "Allow remote connections to this computer", Ink);
    CHAR t[200], ip[16];
    NET_CONFIG nc;
    NetQueryConfig(&nc);
    if (HostError[0]) strcpy(t, HostError);
    else if (!HostWanted) strcpy(t, "Off: nobody can connect to this computer.");
    else if (HostSession) _snprintf(t, sizeof(t), "Connected now: %s.", HostWho);
    else _snprintf(t, sizeof(t), "On: people with an account and a password here can connect to %s (%s), port %u.",
                   ShComputerName[0] ? ShComputerName : "this computer", nc.Configured ? IpText(nc.Address, ip) : "no network", RDP_PORT);
    FontDrawFit(s, Apxw.FontSmall, al.left + 22, al.top + 40, t, HostSession ? RGB(30, 130, 60) : Grey, c.right - al.left - 50);
    /* the status line */
    GdiFillRect(s, MakeRect(c.left, c.bottom - 24, c.right - c.left, 24), RGB(240, 243, 247));
    GdiFillRect(s, MakeRect(c.left, c.bottom - 24, c.right - c.left, 1), Line);
    ShDrawStatusDot(s, c.left + 10, c.bottom - 17, C.Busy ? RGB(230, 170, 30) : RGB(170, 176, 186));
    FontDrawFit(s, Apxw.FontUi, c.left + 28, c.bottom - 7, C.Status[0] ? C.Status : "Not connected.", C.StatusColor ? C.StatusColor : Grey, c.right - c.left - 40);
}

static int RdpHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
    if (C.Connected) {
        r = DiscBtn(c); if (PtInRect(&r, x, y)) return R_DISCONNECT;
        r = FitBtn(c); if (PtInRect(&r, x, y)) return R_FIT;
        r = ViewRect(c); if (PtInRect(&r, x, y)) return R_VIEW;
        return 0;
    }
    for (int i = 0; i < 3; i++) { r = EditRect(c, i); if (PtInRect(&r, x, y)) return R_EDIT + i; }
    r = ConnectBtn(c); if (PtInRect(&r, x, y)) return R_CONNECT;
    r = AllowRect(c); if (PtInRect(&r, x, y)) return R_ALLOW;
    return 0;
}

/* a point in the window -> the other desktop */
static BOOLEAN ToRemote(RECT c, LONG x, LONG y, PUSHORT Rx, PUSHORT Ry)
{
    RECT v = ViewRect(c);
    if (!C.RW || v.right <= v.left || v.bottom <= v.top) return FALSE;
    RPOINT o = Origin(v);
    LONG rx = C.Fit ? (LONG)((LONGLONG)(x - v.left) * C.RW / (v.right - v.left)) : x - v.left + o.x;
    LONG ry = C.Fit ? (LONG)((LONGLONG)(y - v.top) * C.RH / (v.bottom - v.top)) : y - v.top + o.y;
    *Rx = (USHORT)CLAMP(rx, 0, C.RW - 1);
    *Ry = (USHORT)CLAMP(ry, 0, C.RH - 1);
    return TRUE;
}

static VOID RdpClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(Dbl);
    RECT c = ShClientRect(w);
    if (id >= R_EDIT && id < R_EDIT + 3) { C.Focus = id - R_EDIT; ShEditClick(&C.Edit[C.Focus], EditRect(c, C.Focus), x); }
    else if (id == R_CONNECT) Connect();
    else if (id == R_ALLOW) {
        if (!ShIsAdmin()) { ShErrorBox(w, "Remote Desktop", "Only an administrator can let other computers connect to this one."); return; }
        HostWanted = !HostWanted;
        SaveHostSetting();
        HostApply();
    }
    else if (id == R_DISCONNECT) C.Stop = TRUE;
    else if (id == R_FIT) C.Fit = !C.Fit;
    ShInvalidateWindow(w);
}

/* pressing, dragging and letting go over the other desktop */
static VOID RdpDrag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id != R_VIEW || !C.Connected) return;
    RECT c = ShClientRect(w);
    USHORT rx, ry;
    if (!ToRemote(c, x, y, &rx, &ry)) return;
    C.Buttons = Phase == DRAG_END ? 0 : 1;
    Queue('M', rx, ry, (USHORT)C.Buttons, 0);
    C.LastMove = ShTicks();
}

/* the right button: down and up there */
static VOID RdpContext(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id != R_VIEW || !C.Connected) return;
    RECT c = ShClientRect(w);
    USHORT rx, ry;
    if (!ToRemote(c, x, y, &rx, &ry)) return;
    Queue('M', rx, ry, 2, 0);
    Queue('M', rx, ry, 0, 0);
}

static VOID RdpKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (C.Connected) {
        Queue('K', k->Code, (USHORT)((k->E0 ? 1 : 0) | (k->Up ? 2 : 0)), 0, 0);
        return;
    }
    if (C.Busy) return;
    if (k->Up) return;
    if (k->Code == 0x0F && !k->E0) { C.Focus = (C.Focus + (k->Shift ? 2 : 1)) % 3; ShInvalidateWindow(w); return; }
    if (k->Code == 0x1C && !k->E0) { Connect(); ShInvalidateWindow(w); return; }
    if (C.Focus >= 0 && ShEditKey(&C.Edit[C.Focus], k)) ShInvalidateWindow(w);
}

static VOID RdpWheel(PSHWINDOW w, LONG Delta)
{
    if (!C.Connected) return;
    RECT c = ShClientRect(w);
    USHORT rx, ry;
    if (ToRemote(c, ShMouseX, ShMouseY, &rx, &ry)) Queue('M', rx, ry, (USHORT)C.Buttons, (SHORT)Delta);
}

static VOID RdpTick(PSHWINDOW w)
{
    static ULONG lastBlink, lastFrames;
    ULONG blink = (ULONG)(ShTicks() / 530);
    if (C.Dirty || HostDirty) { C.Dirty = HostDirty = FALSE; ShInvalidateWindow(w); }
    if (C.Connected) {
        if (C.Frames != lastFrames) { lastFrames = C.Frames; ShInvalidateWindow(w); }
        /* the pointer over the other desktop: its moves go there, a few times a second */
        RECT c = ShClientRect(w), v = ViewRect(c);
        LONG x = ShMouseX, y = ShMouseY;
        static LONG lx = -1, ly = -1;
        if (ShIsActive(w) && PtInRect(&v, x, y) && (x != lx || y != ly) && ShTicks() - C.LastMove > 30) {
            USHORT rx, ry;
            if (ToRemote(c, x, y, &rx, &ry)) Queue('M', rx, ry, (USHORT)C.Buttons, 0);
            lx = x; ly = y;
            C.LastMove = ShTicks();
        }
    } else if (C.Focus >= 0 && blink != lastBlink) ShInvalidateWindow(w);
    lastBlink = blink;
}

static BOOLEAN RdpQueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (C.Connected) C.Stop = TRUE;
    return TRUE;
}

static VOID RdpOpened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    LoadHostSetting();
    if (!C.Edit[1].Text[0] && ShUserName[0]) ShEditSet(&C.Edit[1], ShUserName, FALSE);
    C.Focus = C.Edit[0].Text[0] ? 2 : 0;
}

VOID RdpInitialize(VOID)
{
    RECT wa = ShWorkArea();
    SHWINDOW *w = &RdpWindow;
    w->Title = "Remote Desktop Connection";
    w->Icon = ShIcons.Rdp16;
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - 640) / 2, wa.top + 40, 640, 480);
    w->MinW = 520;
    w->MinH = 440;
    w->Paint = RdpPaint;
    w->HitTest = RdpHitTest;
    w->Click = RdpClick;
    w->Drag = RdpDrag;
    w->ContextMenu = RdpContext;
    w->Key = RdpKey;
    w->Wheel = RdpWheel;
    w->Tick = RdpTick;
    w->Opened = RdpOpened;
    w->QueryClose = RdpQueryClose;
    w->WantKeyUp = TRUE;
    w->NoDarkFilter = TRUE;
    C.Edit[2].Password = TRUE;
    C.Focus = 0;
    C.Fit = TRUE;
}
