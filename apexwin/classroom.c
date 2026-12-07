/*
 * classroom.c - Classroom (ApexOS Educator and Student, Milestone 39): a teacher watches and guides
 * the computers in a lab, like the classroom-management programs schools use.
 *
 *   the student's side   every ApexOS Student computer listens on TCP port 3391 for its class's
 *                        teacher: a teacher with the class code (Classroom Settings; APEXLAB to
 *                        start with) sees its screen, can take it over, and can send it commands:
 *                        lock it ("Eyes on your teacher": the keyboard and mouse stop), unlock it,
 *                        show a message, open a website, sign out, restart
 *   the teacher's side   Classroom on ApexOS Educator: finds the class's computers (a range of
 *                        addresses, like 10.0.0.10-40), shows them all as live pictures, and does
 *                        those things to the one picked or to all of them; double-click one to
 *                        see it full size and use it
 *
 * It speaks Remote Desktop's protocol (rdp.c), with "ACLS/1 <code>" to start, and three more
 * messages: 'S' (the teacher: send frames at 1/X size, every Y ms), 'Z' (the student: the frames
 * from now on are W x H) and 'C' (the teacher: command X, with Length bytes of text after).
 */
#include "shell.h"
#include "rdpint.h"

SHWINDOW ClassroomWindow, ClassSettingsWindow;

enum { CMD_LOCK = 1, CMD_UNLOCK, CMD_MESSAGE, CMD_WEBSITE, CMD_LOGOFF, CMD_RESTART };

static ULONG Ink = RGB(24, 32, 44), Grey = RGB(96, 110, 126), Line = RGB(214, 220, 228);
static CHAR ClassCode[24] = "APEXLAB";
static const WCHAR ClassIni[] = L"C:\\ApexOS\\classroom.ini";

static VOID LoadCode(VOID)
{
    PCHAR d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(ClassIni, (PVOID *)&d, &n))) return;
    for (ULONG i = 0; i + 5 < n; i++)
        if ((i == 0 || d[i - 1] == '\n') && !_strnicmp(d + i, "Code=", 5)) {
            ULONG k = 0;
            for (i += 5; i < n && d[i] != '\r' && d[i] != '\n' && k + 1 < sizeof(ClassCode); i++) ClassCode[k++] = d[i];
            ClassCode[k] = 0;
            break;
        }
    ExFreePool(d);
}

static NTSTATUS SaveCode(VOID)
{
    CHAR t[64];
    int n = _snprintf(t, sizeof(t), "[Classroom]\r\nCode=%s\r\n", ClassCode);
    return IoWriteWholeFile(ClassIni, t, (ULONG)n);
}

/* ================================================================ the student's side */
static volatile BOOLEAN Locked;
static volatile LONG Watchers;
static CHAR TeacherFrom[64];

typedef struct { UCHAR Type; USHORT A, B, Buttons; SHORT C; CHAR Text[200]; } CLASS_IN;
static CLASS_IN InQ[128];
static volatile ULONG InHead, InTail;

static VOID PushIn(CLASS_IN *e)
{
    if ((InHead + 1) % ARRAYSIZE(InQ) == InTail) return;
    InQ[InHead] = *e;
    InHead = (InHead + 1) % ARRAYSIZE(InQ);
}

/* the screen at 1/Div size, one tile of it, RGB565; TRUE if it changed */
static BOOLEAN GrabScaled(PSURFACE Scr, LONG Div, PUSHORT Prev, LONG PW, LONG x0, LONG y0, LONG w, LONG h, PUSHORT Out)
{
    BOOLEAN changed = FALSE;
    for (LONG y = 0; y < h; y++) {
        PULONG row = Scr->Bits + (y0 + y) * Div * Scr->Stride;
        PUSHORT prev = Prev + (y0 + y) * PW + x0;
        for (LONG x = 0; x < w; x++) {
            ULONG c = row[(x0 + x) * Div];
            USHORT v = (USHORT)(((c >> 8) & 0xF800) | ((c >> 5) & 0x07E0) | ((c >> 3) & 0x001F));
            Out[y * w + x] = v;
            if (prev[x] != v) { changed = TRUE; prev[x] = v; }
        }
    }
    return changed;
}

static VOID AgentSession(PNET_SOCKET k, ULONG From)
{
    CHAR l[200], ip[16];
    if (!RdpRecvLine(k, l, sizeof(l), 10000) || _strnicmp(l, "ACLS/1 ", 7)) return;
    if (_stricmp(l + 7, ClassCode)) {
        CHAR e[] = "-ERR This computer is in another class (the class code is different).\n";
        RdpSendAll(k, e, sizeof(e) - 1);
        DbgPrint("Classroom: a teacher at %s has the wrong class code\n", RdpIpText(From, ip));
        return;
    }
    PSURFACE scr = Apxw.Back;
    LONG W = scr->Width, H = scr->Height;
    int n = _snprintf(l, sizeof(l), "+OK %d %d %s\n", W, H, ShComputerName[0] ? ShComputerName : "APEXOS-PC");
    if (!RdpSendAll(k, l, (ULONG)n)) return;
    __sync_fetch_and_add(&Watchers, 1);
    _snprintf(TeacherFrom, sizeof(TeacherFrom), "%s", RdpIpText(From, ip));
    DbgPrint("Classroom: the teacher at %s is watching\n", TeacherFrom);
    LONG div = 2, every = 400;                                  /* a small picture, a few times a second, until asked for more */
    LONG pw = W / div, ph = H / div;
    PUSHORT prev = ExAllocatePoolWithTag(NonPagedPool, (SIZE_T)W * H * 2, 'slCA');
    PUSHORT tile = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 2, 'slCA');
    PUCHAR packed = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 3 + 16, 'slCA');
    BOOLEAN sizeSent = FALSE, acked = TRUE;
    ULONGLONG last = 0;
    if (prev && tile && packed) {
        memset(prev, 0xA5, (SIZE_T)W * H * 2);
        for (;;) {
            BOOLEAN gone = FALSE;
            while (NetTcpReadable(k)) {
                RDP_MSG m;
                if (!RdpRecvAll(k, &m, sizeof(m), 5000)) { gone = TRUE; break; }
                CLASS_IN e;
                memset(&e, 0, sizeof(e));
                if (m.Type == 'A') acked = TRUE;
                else if (m.Type == 'S') {
                    LONG d = CLAMP((LONG)m.X, 1, 4);
                    every = CLAMP((LONG)m.Y, 40, 2000);
                    if (d != div) { div = d; pw = W / div; ph = H / div; sizeSent = FALSE; memset(prev, 0xA5, (SIZE_T)W * H * 2); }
                } else if (m.Type == 'M' || m.Type == 'K') {
                    e.Type = m.Type; e.A = m.X; e.B = m.Y; e.Buttons = m.W; e.C = (SHORT)m.H;
                    PushIn(&e);
                } else if (m.Type == 'C') {
                    ULONG len = MIN(m.Length, (ULONG)sizeof(e.Text) - 1);
                    if (m.Length > 4096) { gone = TRUE; break; }
                    if (m.Length && !RdpRecvAll(k, e.Text, len, 5000)) { gone = TRUE; break; }
                    for (ULONG skip = m.Length - len; skip; skip--) { CHAR c; if (!RdpRecvAll(k, &c, 1, 5000)) { gone = TRUE; break; } }
                    e.Type = 'C';
                    e.A = m.X;
                    PushIn(&e);
                }
            }
            if (gone || NetTcpStatus(k) != STATUS_SUCCESS) break;
            if (Apxw.Back != scr || scr->Width != W || scr->Height != H) break;
            ULONGLONG now = KeQueryTickCount();
            if (!acked || now - last < (ULONGLONG)every) { KeSleepMs(10); continue; }
            last = now;
            BOOLEAN ok = TRUE;
            if (!sizeSent) {
                RDP_MSG z = { 'Z', 0, (USHORT)pw, (USHORT)ph, 0, 0, 0, 0 };
                ok = RdpSendAll(k, &z, sizeof(z));
                sizeSent = TRUE;
            }
            for (LONG ty = 0; ty < ph && ok; ty += TILE_H)
                for (LONG tx = 0; tx < pw && ok; tx += TILE_W) {
                    LONG tw = MIN(TILE_W, pw - tx), th = MIN(TILE_H, ph - ty);
                    if (!GrabScaled(scr, div, prev, pw, tx, ty, tw, th, tile)) continue;
                    ULONG plen = RdpPack(tile, (ULONG)(tw * th), packed);
                    BOOLEAN raw = plen >= (ULONG)(tw * th * 2);
                    RDP_MSG m = { 'T', (UCHAR)(raw ? 0 : 1), (USHORT)tx, (USHORT)ty, (USHORT)tw, (USHORT)th, 0, raw ? (ULONG)(tw * th * 2) : plen };
                    ok = RdpSendAll(k, &m, sizeof(m)) && RdpSendAll(k, raw ? (PVOID)tile : (PVOID)packed, m.Length);
                }
            RDP_MSG f = { 'F', (UCHAR)(Locked ? 1 : 0), (USHORT)(ShMouseX / div), (USHORT)(ShMouseY / div), 0, 0, 0, 0 };
            if (!ok || !RdpSendAll(k, &f, sizeof(f))) break;
            acked = FALSE;
        }
    }
    if (prev) ExFreePool(prev);
    if (tile) ExFreePool(tile);
    if (packed) ExFreePool(packed);
    __sync_fetch_and_sub(&Watchers, 1);
    DbgPrint("Classroom: the teacher at %s stopped watching\n", TeacherFrom);
}

static VOID AgentSessionThread(PVOID Ctx)
{
    PNET_SOCKET k = Ctx;
    ULONG li, from = 0;
    USHORT lp, rp;
    NetTcpEndpoints(k, &li, &lp, &from, &rp);
    AgentSession(k, from);
    NetTcpClose(k);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID AgentListener(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    PNET_LISTENER ls;
    NTSTATUS st = NetTcpListen(CLASSROOM_PORT, &ls);
    if (!NT_SUCCESS(st)) { DbgPrint("Classroom: port %u couldn't be opened (%08X)\n", CLASSROOM_PORT, st); PsTerminateSystemThread(st); }
    DbgPrint("Classroom: in class %s, listening on port %u\n", ClassCode, CLASSROOM_PORT);
    for (;;) {
        PNET_SOCKET k;
        ULONG from = 0;
        if (!NT_SUCCESS(NetTcpAccept(ls, 1000, &k, &from))) continue;
        if (Watchers >= 4 || !NT_SUCCESS(PsCreateSystemThread(NULL, AgentSessionThread, k, 9, "ClassSession"))) NetTcpClose(k);
    }
}

VOID ClassStartAgent(VOID)
{
    if (!ShEditionHas(FEAT_STUDENT)) return;
    LoadCode();
    PsCreateSystemThread(NULL, AgentListener, NULL, 9, "ClassAgent");
}

BOOLEAN ClassBlocksLocalInput(VOID) { return Locked; }

/* the shell's thread: the teacher's pointer, keys and commands */
BOOLEAN ClassPump(VOID)
{
    BOOLEAN any = FALSE;
    while (InTail != InHead) {
        CLASS_IN e = InQ[InTail];
        InTail = (InTail + 1) % ARRAYSIZE(InQ);
        any = TRUE;
        if (e.Type == 'M') ShInjectMouse(e.A, e.B, e.Buttons, e.C);
        else if (e.Type == 'K') ShInjectKey(e.A, (e.B & 1) != 0, (e.B & 2) != 0);
        else if (e.Type == 'C') {
            e.Text[sizeof(e.Text) - 1] = 0;
            DbgPrint("Classroom: the teacher's command %u \"%s\"\n", e.A, e.Text);
            switch (e.A) {
            case CMD_LOCK: Locked = TRUE; ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height)); break;
            case CMD_UNLOCK: Locked = FALSE; ShInvalidate(MakeRect(0, 0, Apxw.Width, Apxw.Height)); break;
            case CMD_MESSAGE: {
                static PCSTR const ok[] = { "OK" };
                static CHAR text[200];                          /* the box keeps a pointer to it */
                strcpy(text, e.Text);
                if (text[0]) ShMessageBox(NULL, "Message from your teacher", text, MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
                break;
            }
            case CMD_WEBSITE: if (e.Text[0]) BrowserOpenUrl(e.Text); break;
            case CMD_LOGOFF: if (ShAccountCount) ShPowerCommand(SM_CMD_LOGOFF); break;
            case CMD_RESTART: ShPowerCommand(SM_CMD_RESTART); break;
            }
        }
    }
    return any;
}

/* "Eyes on your teacher": over everything while locked */
VOID ClassPaintOverlay(PSURFACE s)
{
    if (!Locked) return;
    RECT full = { 0, 0, (LONG)Apxw.Width, (LONG)Apxw.Height };
    GdiSetClip(s, NULL);
    GdiFillRect(s, full, RGB(16, 18, 24));
    LONG cx = full.right / 2, cy = full.bottom / 2;
    PAPXIMAGE mark = ShIcons.Classroom ? ShIcons.Classroom : Apxw.Logo;
    if (mark) GdiDrawImageScaled(s, mark, MakeRect(cx - 48, cy - 150, 96, 96), 255);
    PCSTR t = "Eyes on your teacher";
    FontDraw(s, Apxw.FontDisplay, cx - FontMeasure(Apxw.FontDisplay, t) / 2, cy - 10, t, RGB(255, 255, 255));
    PCSTR u = "Your teacher has paused this computer for a moment.";
    FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, u) / 2, cy + 24, u, RGB(170, 178, 192));
}

/* ================================================================ Classroom Settings (Student) */
static SH_EDIT CodeEdit;
static CHAR CsNote[120];
enum { CS_EDIT = EL_FIRST, CS_SAVE, CS_CLOSE };
static RECT CsEditRect(RECT c) { return MakeRect(c.left + 130, c.top + 96, 200, 26); }
static RECT CsButton(RECT c, int i) { return MakeRect(c.right - 20 - (2 - i) * 100 + 8, c.bottom - 40, 92, 28); }

static VOID CsPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, RGB(255, 255, 255));
    if (ShIcons.Classroom) GdiDrawImageScaled(s, ShIcons.Classroom, MakeRect(c.left + 20, c.top + 16, 48, 48), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 80, c.top + 36, "Your class", Ink);
    FontDraw(s, Apxw.FontUi, c.left + 80, c.top + 56, "Teachers with this code can see and guide this computer.", Grey);
    FontDraw(s, Apxw.FontUi, c.left + 24, CsEditRect(c).top + 18, "Class code:", Ink);
    ShEditPaint(s, CsEditRect(c), &CodeEdit, TRUE, ((ShTicks() / ShCaretBlink) & 1) == 0);
    CHAR t[120];
    if (Watchers > 0) _snprintf(t, sizeof(t), "Your teacher (%s) can see this computer now.", TeacherFrom);
    else _snprintf(t, sizeof(t), "No teacher is watching right now.");
    FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 156, t, Watchers > 0 ? RGB(30, 120, 60) : Grey);
    if (CsNote[0]) FontDrawFit(s, Apxw.FontSmall, c.left + 24, c.bottom - 20, CsNote, Grey, c.right - c.left - 250);
    ShDrawButton(s, CsButton(c, 0), "Save", w->Hot == CS_SAVE, w->Pressed == CS_SAVE);
    ShDrawButton(s, CsButton(c, 1), "Close", w->Hot == CS_CLOSE, w->Pressed == CS_CLOSE);
}

static int CsHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = CsEditRect(c);
    if (PtInRect(&r, x, y)) return CS_EDIT;
    for (int i = 0; i < 2; i++) { r = CsButton(c, i); if (PtInRect(&r, x, y)) return CS_SAVE + i; }
    return 0;
}

static VOID CsClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == CS_EDIT) ShEditClick(&CodeEdit, CsEditRect(ShClientRect(w)), x);
    else if (id == CS_SAVE) {
        if (!ShIsAdmin()) { ShErrorBox(w, "Classroom Settings", "Only an administrator can change the class code."); return; }
        if (!CodeEdit.Text[0]) { strcpy(CsNote, "The class code can't be empty."); }
        else {
            strncpy(ClassCode, CodeEdit.Text, sizeof(ClassCode) - 1);
            NTSTATUS st = SaveCode();
            _snprintf(CsNote, sizeof(CsNote), NT_SUCCESS(st) ? "Saved: this computer is in class %s." : "In class %s until restart (C: isn't writable).", ClassCode);
        }
    } else if (id == CS_CLOSE) { ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

static VOID CsKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C && !k->E0) { CsClick(w, CS_SAVE, 0, 0, FALSE); return; }
    if (ShEditKey(&CodeEdit, k)) ShInvalidateWindow(w);
}

static VOID CsTick(PSHWINDOW w)
{
    static ULONG lastBlink;
    static LONG lastW = -1;
    ULONG b = (ULONG)(ShTicks() / ShCaretBlink);
    if (b != lastBlink || lastW != Watchers) { lastBlink = b; lastW = Watchers; ShInvalidateWindow(w); }
}

static VOID CsOpened(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); LoadCode(); ShEditSet(&CodeEdit, ClassCode, TRUE); CsNote[0] = 0; }

/* ================================================================ the teacher's side */
#define MAX_PCS 16
typedef struct { UCHAR Type; USHORT A, B, Buttons; SHORT D; CHAR Text[200]; } OUT_MSG;
typedef struct {
    BOOLEAN Used, Hidden;                /* Hidden: nothing answered there (from a range) */
    ULONG Address;
    CHAR Name[48], Status[96];
    volatile BOOLEAN Connected, Stop, Dirty, Gone, Running;
    volatile BOOLEAN IsLocked;
    PSURFACE Surf;                       /* its screen, at the size it sends */
    volatile LONG SW, SH, PX, PY;
    LONG FullW, FullH;
    OUT_MSG Out[64];
    volatile ULONG OutHead, OutTail;
    ULONG Frames;
} PC;
static PC Pcs[MAX_PCS];
static int Sel = -1, Full = -1;          /* the picked one; the one shown full size */
static SH_EDIT EdRange, EdCode, EdText;
static int Focus;
static CHAR TNote[160];

enum { T_RANGE = EL_FIRST, T_FIND, T_CODE, T_TEXT, T_MSG, T_WEB, T_LOCK, T_UNLOCK, T_LOGOFF, T_RESTART, T_BACK, T_VIEW, T_PC = 60 };

static VOID Post(PC *p, UCHAR Type, USHORT A, USHORT B, USHORT Buttons, SHORT D, PCSTR Text)
{
    ULONG next = (p->OutHead + 1) % ARRAYSIZE(p->Out);
    if (next == p->OutTail) return;
    OUT_MSG *m = &p->Out[p->OutHead];
    m->Type = Type; m->A = A; m->B = B; m->Buttons = Buttons; m->D = D;
    m->Text[0] = 0;
    if (Text) { strncpy(m->Text, Text, sizeof(m->Text) - 1); m->Text[sizeof(m->Text) - 1] = 0; }
    p->OutHead = next;
}

static VOID PcThread(PVOID Ctx)
{
    PC *p = Ctx;
    PNET_SOCKET k = NULL;
    PUSHORT px = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 2, 'slCT');
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, TILE_W * TILE_H * 3 + 16, 'slCT');
    CHAR l[200], ip[16];
    if (!px || !buf) goto done;
    if (!NT_SUCCESS(NetTcpConnect(p->Address, CLASSROOM_PORT, 3000, &k))) { k = NULL; strcpy(p->Status, "Not found"); p->Gone = TRUE; goto done; }
    int n = _snprintf(l, sizeof(l), "ACLS/1 %s\n", EdCode.Text[0] ? EdCode.Text : "APEXLAB");
    if (!RdpSendAll(k, l, (ULONG)n) || !RdpRecvLine(k, l, sizeof(l), 8000)) { strcpy(p->Status, "Didn't answer"); p->Gone = TRUE; goto done; }
    if (strncmp(l, "+OK ", 4)) { _snprintf(p->Status, sizeof(p->Status), "%s", l[0] == '-' ? l + 5 : "Not a Student computer"); goto done; }
    PCSTR q = l + 4;
    LONG fw = 0, fh = 0;
    while (*q >= '0' && *q <= '9') fw = fw * 10 + (*q++ - '0');
    while (*q == ' ') q++;
    while (*q >= '0' && *q <= '9') fh = fh * 10 + (*q++ - '0');
    while (*q == ' ') q++;
    strncpy(p->Name, *q ? q : RdpIpText(p->Address, ip), sizeof(p->Name) - 1);
    p->FullW = fw; p->FullH = fh;
    p->Connected = TRUE;
    strcpy(p->Status, "Connected");
    DbgPrint("Classroom: watching %s (%s)\n", p->Name, RdpIpText(p->Address, ip));
    p->Dirty = TRUE;
    while (!p->Stop) {
        BOOLEAN sent = FALSE;
        while (p->OutTail != p->OutHead) {
            OUT_MSG o = p->Out[p->OutTail];
            p->OutTail = (p->OutTail + 1) % ARRAYSIZE(p->Out);
            ULONG tl = o.Type == 'C' ? (ULONG)strlen(o.Text) : 0;
            RDP_MSG m = { o.Type, 0, o.A, o.B, o.Buttons, (USHORT)o.D, 0, tl };
            if (!RdpSendAll(k, &m, sizeof(m)) || (tl && !RdpSendAll(k, o.Text, tl))) { p->Stop = TRUE; break; }
            sent = TRUE;
        }
        if (p->Stop) break;
        if (!NetTcpReadable(k)) {
            if (NetTcpStatus(k) != STATUS_SUCCESS) break;
            if (!sent) KeSleepMs(8);
            continue;
        }
        RDP_MSG m;
        if (!RdpRecvAll(k, &m, sizeof(m), 10000)) break;
        if (m.Type == 'Z') {
            if (m.X < 16 || m.Y < 16 || m.X > 4096 || m.Y > 4096) break;
            PSURFACE ns = GdiCreateSurface(m.X, m.Y);
            if (!ns) break;
            GdiFillRect(ns, MakeRect(0, 0, m.X, m.Y), RGB(0, 0, 0));
            /* the window stops drawing the old one before it goes */
            PSURFACE old = p->Surf;
            p->Surf = NULL;
            if (old) { KeSleepMs(80); GdiFreeSurface(old); }
            p->SW = m.X; p->SH = m.Y;
            p->Surf = ns;
        } else if (m.Type == 'T') {
            if (m.Length > TILE_W * TILE_H * 3 || m.W > TILE_W || m.H > TILE_H || !RdpRecvAll(k, buf, m.Length, 10000)) break;
            PSURFACE sf = p->Surf;
            if (!sf) continue;
            ULONG cnt = (ULONG)m.W * m.H;
            if (m.Enc) RdpUnpack(buf, m.Length, px, cnt); else memcpy(px, buf, MIN(m.Length, cnt * 2));
            for (ULONG y = 0; y < m.H && m.Y + y < (ULONG)sf->Height; y++) {
                PULONG row = sf->Bits + (m.Y + y) * sf->Stride + m.X;
                for (ULONG x = 0; x < m.W && m.X + x < (ULONG)sf->Width; x++) {
                    USHORT v = px[y * m.W + x];
                    ULONG r = (v >> 11) & 31, g = (v >> 5) & 63, b = v & 31;
                    row[x] = 0xFF000000 | ((r << 3 | r >> 2) << 16) | ((g << 2 | g >> 4) << 8) | (b << 3 | b >> 2);
                }
            }
        } else if (m.Type == 'F') {
            p->PX = m.X; p->PY = m.Y;
            p->IsLocked = m.Enc != 0;
            p->Frames++;
            p->Dirty = TRUE;
            RDP_MSG a = { 'A', 0, 0, 0, 0, 0, 0, 0 };
            if (!RdpSendAll(k, &a, sizeof(a))) break;
        } else break;
    }
    if (!p->Stop) strcpy(p->Status, "Disconnected");
done:
    p->Connected = FALSE;
    p->Dirty = TRUE;
    if (k) NetTcpClose(k);
    if (p->Stop) p->Used = FALSE;                            /* Classroom closed: the place is free again */
    p->Running = FALSE;
    if (px) ExFreePool(px);
    if (buf) ExFreePool(buf);
    PsTerminateSystemThread(STATUS_SUCCESS);
}

static VOID AddPc(ULONG Address, BOOLEAN FromRange)
{
    for (int i = 0; i < MAX_PCS; i++) if (Pcs[i].Used && Pcs[i].Address == Address && (Pcs[i].Running || Pcs[i].Connected)) return;
    for (int i = 0; i < MAX_PCS; i++) {
        PC *p = &Pcs[i];
        if (p->Running || (p->Used && p->Address != Address)) continue;   /* a free place, or this one's, to try again */
        PSURFACE keep = p->Surf;
        if (keep) GdiFreeSurface(keep);
        memset(p, 0, sizeof(*p));
        p->Used = TRUE;
        p->Address = Address;
        p->Hidden = FromRange;           /* shown once it answers */
        CHAR ip[16];
        strcpy(p->Name, RdpIpText(Address, ip));
        strcpy(p->Status, "Connecting...");
        p->Running = TRUE;
        if (!NT_SUCCESS(PsCreateSystemThread(NULL, PcThread, p, 9, "ClassPc"))) p->Used = p->Running = FALSE;
        return;
    }
}

static BOOLEAN ParseIp(PCSTR s, PULONG Out, PCSTR *End)
{
    ULONG a = 0;
    for (int i = 0; i < 4; i++) {
        if (*s < '0' || *s > '9') return FALSE;
        ULONG v = 0;
        while (*s >= '0' && *s <= '9') v = v * 10 + (ULONG)(*s++ - '0');
        if (v > 255) return FALSE;
        a = a << 8 | v;
        if (i < 3) { if (*s != '.') return FALSE; s++; }
    }
    *Out = a;
    *End = s;
    return TRUE;
}

/* "10.0.0.10-40", "10.0.0.10-10.0.0.40", "10.0.0.5, 10.0.0.9" */
static VOID Find(VOID)
{
    PCSTR s = EdRange.Text;
    int added = 0;
    while (*s) {
        while (*s == ' ' || *s == ',' || *s == ';') s++;
        if (!*s) break;
        ULONG a, b;
        PCSTR e;
        if (!ParseIp(s, &a, &e)) { strcpy(TNote, "Type addresses like 10.0.0.10-40 or 10.0.0.5, 10.0.0.9."); return; }
        s = e;
        b = a;
        if (*s == '-') {
            s++;
            if (!ParseIp(s, &b, &e)) {                           /* just the last number */
                ULONG v = 0;
                while (*s >= '0' && *s <= '9') v = v * 10 + (ULONG)(*s++ - '0');
                b = (a & 0xFFFFFF00) | MIN(v, 255u);
            } else s = e;
        }
        if (b < a || b - a > 64) { strcpy(TNote, "A range can have 64 computers at most."); return; }
        for (ULONG x = a; x <= b; x++) { AddPc(x, a != b); added++; }
    }
    _snprintf(TNote, sizeof(TNote), "Looking for %d computer%s with class code %s...", added, added == 1 ? "" : "s", EdCode.Text);
}

static int Shown(int *Index)                                  /* the computers in the grid */
{
    int n = 0;
    for (int i = 0; i < MAX_PCS; i++) if (Pcs[i].Used && !(Pcs[i].Hidden && !Pcs[i].Connected)) Index[n++] = i;
    return n;
}

/* the commands go to the picked computer, or to all of them */
static VOID Command(int Cmd, PCSTR Text)
{
    int n = 0;
    for (int i = 0; i < MAX_PCS; i++) {
        PC *p = &Pcs[i];
        if (!p->Used || !p->Connected) continue;
        int target = Full >= 0 ? Full : Sel;
        if (target >= 0 && target != i) continue;
        Post(p, 'C', (USHORT)Cmd, 0, 0, 0, Text);
        n++;
    }
    static const PCSTR what[] = { "", "Locked", "Unlocked", "Message sent to", "Website opened on", "Signed out", "Restarting" };
    _snprintf(TNote, sizeof(TNote), "%s %d computer%s.", what[Cmd], n, n == 1 ? "" : "s");
}

/* ---------------------------------------------------------------- the window */
#define TOOL_H 106
static RECT TRange(RECT c) { return MakeRect(c.left + 92, c.top + 10, 190, 26); }
static RECT TFind(RECT c) { return MakeRect(c.left + 290, c.top + 9, 80, 28); }
static RECT TCode(RECT c) { return MakeRect(c.left + 470, c.top + 10, 110, 26); }
static RECT TText(RECT c) { return MakeRect(c.left + 92, c.top + 42, MAX(160, c.right - c.left - 92 - 260), 26); }
static RECT TBtn(RECT c, int id)
{
    switch (id) {
    case T_MSG: return MakeRect(c.right - 254, c.top + 41, 120, 28);
    case T_WEB: return MakeRect(c.right - 128, c.top + 41, 120, 28);
    default: return MakeRect(c.left + 10 + (id - T_LOCK) * 104, c.top + 74, 98, 28);
    }
}
static RECT Grid(RECT c) { return (RECT){ c.left + 10, c.top + TOOL_H + 8, c.right - 10, c.bottom - 26 }; }
static RECT TileRect(RECT c, int k, int n)
{
    RECT g = Grid(c);
    LONG gw = g.right - g.left, gh = g.bottom - g.top;
    int cols = 1;
    while (cols * cols < n) cols++;
    cols = MAX(cols, MIN(n, (int)(gw / 260)));
    cols = MAX(cols, 1);
    int rows = (n + cols - 1) / cols;
    LONG w = (gw - (cols - 1) * 10) / cols, h = MIN((LONG)(w * 3 / 4) + 24, (gh - (rows - 1) * 10) / MAX(rows, 1));
    w = MIN(w, (h - 24) * 4 / 3);
    return MakeRect(g.left + (k % cols) * (w + 10), g.top + (k / cols) * (h + 10), w, h);
}
static RECT FullView(RECT c, const PC *p)
{
    RECT a = { c.left, c.top + TOOL_H, c.right, c.bottom - 26 };
    LONG aw = a.right - a.left, ah = a.bottom - a.top;
    if (!p->FullW || !p->FullH) return a;
    LONG w = aw, h = (LONG)((LONGLONG)aw * p->FullH / p->FullW);
    if (h > ah) { h = ah; w = (LONG)((LONGLONG)ah * p->FullW / p->FullH); }
    return MakeRect(a.left + (aw - w) / 2, a.top + (ah - h) / 2, w, h);
}

static VOID DrawScreen(PSURFACE s, RECT r, PC *p)
{
    PSURFACE sf = p->Surf;
    LONG sw = sf ? sf->Width : 0, sh = sf ? sf->Height : 0;
    if (sf && p->Connected) GdiStretchSurface(s, r, sf, MakeRect(0, 0, sw, sh), 0);
    else {
        GdiFillRect(s, r, RGB(40, 44, 52));
        LONG tw = FontMeasure(Apxw.FontUi, p->Status);
        FontDraw(s, Apxw.FontUi, (r.left + r.right - tw) / 2, (r.top + r.bottom) / 2 + 5, p->Status, RGB(200, 206, 216));
    }
    if (p->IsLocked && p->Connected) {
        RECT b = MakeRect(r.left + 6, r.top + 6, 64, 20);
        GdiRoundRect(s, b, 4, RGB(200, 60, 50), RGB(200, 60, 50));
        FontDraw(s, Apxw.FontSmall, b.left + 9, b.top + 14, "Locked", RGB(255, 255, 255));
    }
}

static VOID ClassPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    BOOLEAN blink = ((ShTicks() / ShCaretBlink) & 1) == 0;
    GdiFillRect(s, c, RGB(246, 247, 250));
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, TOOL_H), RGB(255, 255, 255));
    GdiFillRect(s, MakeRect(c.left, c.top + TOOL_H - 1, c.right - c.left, 1), Line);
    FontDraw(s, Apxw.FontUi, c.left + 10, c.top + 28, "Computers:", Ink);
    ShEditPaint(s, TRange(c), &EdRange, Focus == 0, blink);
    ShDrawButton(s, TFind(c), "Find", w->Hot == T_FIND, w->Pressed == T_FIND);
    FontDraw(s, Apxw.FontUi, c.left + 384, c.top + 28, "Class code:", Ink);
    ShEditPaint(s, TCode(c), &EdCode, Focus == 1, blink);
    FontDraw(s, Apxw.FontUi, c.left + 10, c.top + 60, "Message or", Ink);
    FontDraw(s, Apxw.FontSmall, c.left + 10, c.top + 74, "website:", Ink);
    ShEditPaint(s, TText(c), &EdText, Focus == 2, blink);
    ShDrawButton(s, TBtn(c, T_MSG), "Send message", w->Hot == T_MSG, w->Pressed == T_MSG);
    ShDrawButton(s, TBtn(c, T_WEB), "Open website", w->Hot == T_WEB, w->Pressed == T_WEB);
    static const PCSTR acts[4] = { "Lock", "Unlock", "Sign out", "Restart" };
    for (int i = 0; i < 4; i++) ShDrawButton(s, TBtn(c, T_LOCK + i), acts[i], w->Hot == T_LOCK + i, w->Pressed == T_LOCK + i);
    int target = Full >= 0 ? Full : Sel;
    CHAR t[160];
    if (target >= 0) _snprintf(t, sizeof(t), "For: %s", Pcs[target].Name);
    else strcpy(t, "For: every computer (click one to pick it)");
    FontDrawFit(s, Apxw.FontUi, TBtn(c, T_RESTART).right + 16, c.top + 93, t, Grey, c.right - TBtn(c, T_RESTART).right - 120);
    if (Full >= 0) ShDrawButton(s, MakeRect(c.right - 100, c.top + 74, 90, 28), "Back", w->Hot == T_BACK, w->Pressed == T_BACK);
    RECT clip = s->Clip, gc;
    RECT g = { c.left, c.top + TOOL_H, c.right, c.bottom - 24 };
    if (IntersectRect(&gc, &clip, &g)) {
        GdiSetClip(s, &gc);
        if (Full >= 0 && Pcs[Full].Used) {
            PC *p = &Pcs[Full];
            GdiFillRect(s, g, RGB(0, 0, 0));
            RECT v = FullView(c, p);
            DrawScreen(s, v, p);
            if (p->Connected && p->SW) {                          /* its pointer */
                LONG px = v.left + p->PX * (v.right - v.left) / MAX(p->SW, 1), py = v.top + p->PY * (v.bottom - v.top) / MAX(p->SH, 1);
                for (LONG i = 0; i < 12; i++) GdiFillRect(s, MakeRect(px, py + i, i / 2 + 1, 1), RGB(255, 255, 255));
                GdiFillRect(s, MakeRect(px - 1, py, 1, 12), RGB(0, 0, 0));
            }
        } else {
            int idx[MAX_PCS], n = Shown(idx);
            if (!n) {
                FontDraw(s, Apxw.FontUiBold, c.left + 24, c.top + TOOL_H + 40, "No computers yet", Ink);
                FontDraw(s, Apxw.FontUi, c.left + 24, c.top + TOOL_H + 62, "Type the lab's addresses (like 10.0.0.10-40) and the class code, then Find.", Grey);
                FontDraw(s, Apxw.FontUi, c.left + 24, c.top + TOOL_H + 82, "Student computers show their class code in Classroom Settings (APEXLAB to start with).", Grey);
            }
            for (int k = 0; k < n; k++) {
                PC *p = &Pcs[idx[k]];
                RECT r = TileRect(c, k, n), scr = { r.left, r.top, r.right, r.bottom - 24 };
                BOOLEAN sel = Sel == idx[k];
                GdiFillRect(s, r, sel ? RGB(220, 232, 250) : RGB(255, 255, 255));
                DrawScreen(s, InflateRectR(scr, -3), p);
                GdiRoundFrame(s, r, 0, sel ? RGB(40, 110, 210) : w->Hot == T_PC + idx[k] ? RGB(150, 170, 200) : Line);
                if (sel) GdiRoundFrame(s, InflateRectR(r, -1), 0, RGB(40, 110, 210));
                ShDrawStatusDot(s, r.left + 8, r.bottom - 17, p->Connected ? RGB(40, 170, 80) : RGB(170, 176, 186));
                FontDrawFit(s, Apxw.FontUi, r.left + 24, r.bottom - 7, p->Name, Ink, r.right - r.left - 30);
            }
        }
        GdiSetClip(s, &clip);
    }
    GdiFillRect(s, MakeRect(c.left, c.bottom - 24, c.right - c.left, 24), RGB(240, 243, 247));
    GdiFillRect(s, MakeRect(c.left, c.bottom - 24, c.right - c.left, 1), Line);
    FontDrawFit(s, Apxw.FontUi, c.left + 10, c.bottom - 7, TNote[0] ? TNote : (Full >= 0 ? "You're using this computer: point at its screen to type there. Back shows the whole class." : "Double-click a computer to see it full size and use it."),
                Grey, c.right - c.left - 20);
}

static int ClassHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r;
#define HIT(rc, id) do { r = (rc); if (PtInRect(&r, x, y)) return (id); } while (0)
    HIT(TRange(c), T_RANGE); HIT(TFind(c), T_FIND); HIT(TCode(c), T_CODE); HIT(TText(c), T_TEXT);
    for (int id = T_MSG; id <= T_RESTART; id++) HIT(TBtn(c, id), id);
    if (Full >= 0) {
        HIT(MakeRect(c.right - 100, c.top + 74, 90, 28), T_BACK);
        HIT(FullView(c, &Pcs[Full]), T_VIEW);
        return 0;
    }
    int idx[MAX_PCS], n = Shown(idx);
    for (int k = 0; k < n; k++) HIT(TileRect(c, k, n), T_PC + idx[k]);
#undef HIT
    return 0;
}

static VOID SetSpeed(int i, BOOLEAN FullSize)
{
    if (i < 0 || !Pcs[i].Used) return;
    Post(&Pcs[i], 'S', (USHORT)(FullSize ? 1 : 2), (USHORT)(FullSize ? 80 : 400), 0, 0, NULL);
}

static BOOLEAN ToRemote(RECT c, LONG x, LONG y, PUSHORT Rx, PUSHORT Ry)
{
    if (Full < 0) return FALSE;
    PC *p = &Pcs[Full];
    RECT v = FullView(c, p);
    if (!p->FullW || v.right <= v.left) return FALSE;
    *Rx = (USHORT)CLAMP((LONG)((LONGLONG)(x - v.left) * p->FullW / (v.right - v.left)), 0, p->FullW - 1);
    *Ry = (USHORT)CLAMP((LONG)((LONGLONG)(y - v.top) * p->FullH / (v.bottom - v.top)), 0, p->FullH - 1);
    return TRUE;
}

static VOID ClassClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    RECT c = ShClientRect(w);
    if (id == T_RANGE) { Focus = 0; ShEditClick(&EdRange, TRange(c), x); }
    else if (id == T_CODE) { Focus = 1; ShEditClick(&EdCode, TCode(c), x); }
    else if (id == T_TEXT) { Focus = 2; ShEditClick(&EdText, TText(c), x); }
    else if (id == T_FIND) Find();
    else if (id == T_MSG) { if (EdText.Text[0]) Command(CMD_MESSAGE, EdText.Text); else strcpy(TNote, "Type the message first."); }
    else if (id == T_WEB) { if (EdText.Text[0]) Command(CMD_WEBSITE, EdText.Text); else strcpy(TNote, "Type the website's address first."); }
    else if (id == T_LOCK) Command(CMD_LOCK, NULL);
    else if (id == T_UNLOCK) Command(CMD_UNLOCK, NULL);
    else if (id == T_LOGOFF) Command(CMD_LOGOFF, NULL);
    else if (id == T_RESTART) Command(CMD_RESTART, NULL);
    else if (id == T_BACK) { SetSpeed(Full, FALSE); Sel = Full; Full = -1; TNote[0] = 0; }
    else if (id >= T_PC && id < T_PC + MAX_PCS) {
        int i = id - T_PC;
        if (Dbl && Pcs[i].Connected) { Full = i; Sel = i; SetSpeed(i, TRUE); TNote[0] = 0; }
        else Sel = Sel == i ? -1 : i;
    }
    ShInvalidateWindow(w);
}

static VOID ClassDrag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    if (id != T_VIEW || Full < 0) return;
    USHORT rx, ry;
    if (ToRemote(ShClientRect(w), x, y, &rx, &ry)) Post(&Pcs[Full], 'M', rx, ry, (USHORT)(Phase == DRAG_END ? 0 : 1), 0, NULL);
}

static VOID ClassContext(PSHWINDOW w, int id, LONG x, LONG y)
{
    if (id != T_VIEW || Full < 0) return;
    USHORT rx, ry;
    if (!ToRemote(ShClientRect(w), x, y, &rx, &ry)) return;
    Post(&Pcs[Full], 'M', rx, ry, 2, 0, NULL);
    Post(&Pcs[Full], 'M', rx, ry, 0, 0, NULL);
}

static VOID ClassKey(PSHWINDOW w, PKEY_EVENT k)
{
    RECT c = ShClientRect(w);
    RECT v = Full >= 0 ? FullView(c, &Pcs[Full]) : (RECT){ 0, 0, 0, 0 };
    if (Full >= 0 && PtInRect(&v, ShMouseX, ShMouseY)) {          /* over its screen: the keys go there */
        Post(&Pcs[Full], 'K', k->Code, (USHORT)((k->E0 ? 1 : 0) | (k->Up ? 2 : 0)), 0, 0, NULL);
        return;
    }
    if (k->Up) return;
    PSH_EDIT e = Focus == 0 ? &EdRange : Focus == 1 ? &EdCode : &EdText;
    if (k->Code == 0x0F && !k->E0) { Focus = (Focus + 1) % 3; ShInvalidateWindow(w); return; }
    if (k->Code == 0x1C && !k->E0) { if (Focus == 2) ClassClick(w, T_MSG, 0, 0, FALSE); else ClassClick(w, T_FIND, 0, 0, FALSE); return; }
    if (ShEditKey(e, k)) ShInvalidateWindow(w);
}

static VOID ClassTick(PSHWINDOW w)
{
    static ULONG lastBlink;
    BOOLEAN dirty = FALSE;
    for (int i = 0; i < MAX_PCS; i++) if (Pcs[i].Used && Pcs[i].Dirty) { Pcs[i].Dirty = FALSE; dirty = TRUE; }
    for (int i = 0; i < MAX_PCS; i++) {
        PC *p = &Pcs[i];
        if (p->Used && p->Gone && p->Hidden && !p->Running) p->Used = FALSE;   /* nothing there: forgotten */
    }
    if (Full >= 0 && !Pcs[Full].Connected) { Full = -1; dirty = TRUE; }
    /* the pointer over a computer shown full size: its moves go there */
    if (Full >= 0 && ShIsActive(w)) {
        RECT c = ShClientRect(w);
        static LONG lx = -1, ly = -1;
        static ULONGLONG lt;
        USHORT rx, ry;
        RECT v = FullView(c, &Pcs[Full]);
        if (PtInRect(&v, ShMouseX, ShMouseY) && (ShMouseX != lx || ShMouseY != ly) && ShTicks() - lt > 30 && ToRemote(c, ShMouseX, ShMouseY, &rx, &ry)) {
            Post(&Pcs[Full], 'M', rx, ry, 0, 0, NULL);
            lx = ShMouseX; ly = ShMouseY; lt = ShTicks();
        }
    }
    ULONG b = (ULONG)(ShTicks() / ShCaretBlink);
    if (dirty || b != lastBlink) ShInvalidateWindow(w);
    lastBlink = b;
}

static BOOLEAN ClassQueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < MAX_PCS; i++) { if (Pcs[i].Running) Pcs[i].Stop = TRUE; else Pcs[i].Used = FALSE; }
    Sel = Full = -1;
    return TRUE;
}

static VOID ClassOpened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    if (!EdCode.Text[0]) { LoadCode(); ShEditSet(&EdCode, ClassCode, FALSE); }
    if (!EdRange.Text[0]) {                                     /* this computer's network, to start with */
        NET_CONFIG nc;
        NetQueryConfig(&nc);
        CHAR t[48];
        if (nc.Configured) _snprintf(t, sizeof(t), "%u.%u.%u.2-254", (nc.Address >> 24) & 255, (nc.Address >> 16) & 255, (nc.Address >> 8) & 255);
        else strcpy(t, "10.0.0.10-40");
        ShEditSet(&EdRange, t, TRUE);
    }
    Focus = 0;
    TNote[0] = 0;
}

VOID ClassroomInitialize(VOID)
{
    RECT wa = ShWorkArea();
    SHWINDOW *w = &ClassroomWindow;
    w->Title = "Classroom";
    w->Icon = ShIcons.Classroom16;
    LONG ww = MIN(980, wa.right - wa.left), wh = MIN(680, wa.bottom - wa.top);
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh);
    w->MinW = 760;
    w->MinH = 480;
    w->Paint = ClassPaint;
    w->HitTest = ClassHitTest;
    w->Click = ClassClick;
    w->Drag = ClassDrag;
    w->ContextMenu = ClassContext;
    w->Key = ClassKey;
    w->Tick = ClassTick;
    w->Opened = ClassOpened;
    w->QueryClose = ClassQueryClose;
    w->WantKeyUp = TRUE;
    w->NoDarkFilter = TRUE;

    w = &ClassSettingsWindow;
    w->Title = "Classroom Settings";
    w->Icon = ShIcons.Classroom16;
    w->Rect = MakeRect(wa.left + (wa.right - wa.left - 460) / 2, wa.top + 80, 460, 260);
    w->FixedSize = TRUE;
    w->Paint = CsPaint;
    w->HitTest = CsHitTest;
    w->Click = CsClick;
    w->Key = CsKey;
    w->Tick = CsTick;
    w->Opened = CsOpened;
}
