/*
 * spotlight.c - Apex Search (Milestone 36): Alt+Space or Win+S, a search box in the middle of the
 * screen, like the Mac's Spotlight. Type and it finds programs, settings, your files and folders,
 * works out sums (2*(3+4)/5), and offers to search the web. Enter opens the highlighted one.
 *
 * Files come from an index of your folders (C:\Users\<you>), made in the background the first time
 * and again when it's more than a minute old.
 */
#include "shell.h"

SHWINDOW SearchWindow;

/* ------------------------------------------------------------ the file index */
#define IDX_MAX 6000
typedef struct { PWCHAR Path; USHORT NameAt; BOOLEAN Dir; } IDX_ENTRY;
static IDX_ENTRY *Idx, *IdxNew;
static ULONG IdxCount, IdxNewCount;
static volatile BOOLEAN Indexing;
static ULONGLONG IdxTime;
static IDX_ENTRY *volatile IdxReady;          /* a finished index, for the desktop thread to swap in */
static volatile ULONG IdxReadyCount;

static VOID IdxAdd(PCWSTR Path, BOOLEAN Dir)
{
    if (IdxNewCount >= IDX_MAX) return;
    SIZE_T n = wcslen(Path);
    PWCHAR p = ExAllocatePoolWithTag(NonPagedPool, (n + 1) * 2, 'xdIS');
    if (!p) return;
    memcpy(p, Path, (n + 1) * 2);
    USHORT at = 0;
    for (SIZE_T i = 0; i < n; i++) if (p[i] == '\\') at = (USHORT)(i + 1);
    IdxNew[IdxNewCount++] = (IDX_ENTRY){ p, at, Dir };
}

static VOID Walk(PCWSTR Dir, ULONG Depth)
{
    HANDLE h;
    if (Depth > 7 || IdxNewCount >= IDX_MAX || !NT_SUCCESS(ZwOpenFile(&h, Dir, FILE_DIRECTORY_FILE))) return;
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'xdIS');
    PWCHAR child = ExAllocatePoolWithTag(NonPagedPool, 520, 'xdIS');
    ULONG got;
    BOOLEAN restart = TRUE;
    while (buf && child && IdxNewCount < IDX_MAX && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 8192, FALSE, restart, &got))) {
        restart = FALSE;
        for (PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;;
             d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset)) {
            WCHAR name[128];
            ULONG n = MIN(d->FileNameLength / 2, 127u);
            memcpy(name, d->FileName, n * 2);
            name[n] = 0;
            BOOLEAN dir = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            BOOLEAN hidden = (d->FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) != 0;
            if (name[0] != '.' && !hidden) {
                ShJoinPath(child, 260, Dir, name);
                IdxAdd(child, dir);
                if (dir) Walk(child, Depth + 1);
            }
            if (!d->NextEntryOffset) break;
        }
    }
    if (buf) ExFreePool(buf);
    if (child) ExFreePool(child);
    ZwClose(h);
}

static VOID IndexThread(PVOID Ctx)
{
    UNREFERENCED_PARAMETER(Ctx);
    WCHAR root[260];
    IdxNew = ExAllocatePoolWithTag(NonPagedPool, IDX_MAX * sizeof(IDX_ENTRY), 'xdIS');
    IdxNewCount = 0;
    if (IdxNew && ShGetUserFolder(NULL, root, ARRAYSIZE(root), FALSE)) Walk(root, 0);
    /* the desktop thread swaps it in (TakeIndex): only it reads the index */
    IdxReadyCount = IdxNewCount;
    IdxReady = IdxNew;
    IdxNew = NULL;
    IdxTime = KeQueryTickCount();
    DbgPrint("Search: %u files and folders indexed\n", IdxReadyCount);
    Indexing = FALSE;
    if (SearchWindow.Open) ShInvalidateWindow(&SearchWindow);
}

static VOID TakeIndex(VOID)
{
    IDX_ENTRY *n = IdxReady;
    if (!n) return;
    if (Idx) {
        for (ULONG i = 0; i < IdxCount; i++) ExFreePool(Idx[i].Path);
        ExFreePool(Idx);
    }
    Idx = n;
    IdxCount = IdxReadyCount;
    IdxReady = NULL;
}

static VOID Reindex(VOID)
{
    if (Indexing || IdxReady || IoQueryDriveKind('C') != DRIVE_KIND_FIXED) return;
    if (IdxTime && KeQueryTickCount() - IdxTime < 60000) return;
    Indexing = TRUE;
    if (!NT_SUCCESS(PsCreateSystemThread(NULL, IndexThread, NULL, 7, "Search indexer"))) Indexing = FALSE;
}

/* ------------------------------------------------------------ sums: fixed point, six decimals */
#define FX 1000000LL
static PCSTR Ep;
static BOOLEAN EvalBad;
static LONGLONG Expr(VOID);

static VOID Skip(VOID) { while (*Ep == ' ') Ep++; }
static LONGLONG Atom(VOID)
{
    Skip();
    if (*Ep == '(') { Ep++; LONGLONG v = Expr(); Skip(); if (*Ep == ')') Ep++; else EvalBad = TRUE; return v; }
    if (*Ep == '-') { Ep++; return -Atom(); }
    if (*Ep == '+') { Ep++; return Atom(); }
    if (!((*Ep >= '0' && *Ep <= '9') || *Ep == '.')) { EvalBad = TRUE; return 0; }
    LONGLONG ip = 0, fp = 0, scale = FX;
    while (*Ep >= '0' && *Ep <= '9') { ip = ip * 10 + (*Ep++ - '0'); if (ip > 9000000000000LL) EvalBad = TRUE; }
    if (*Ep == '.') { Ep++; while (*Ep >= '0' && *Ep <= '9') { if (scale > 1) { scale /= 10; fp += (*Ep - '0') * scale; } Ep++; } }
    return ip * FX + fp;
}
static LONGLONG Power(VOID)
{
    LONGLONG b = Atom();
    Skip();
    if (*Ep == '^') {
        Ep++;
        LONGLONG e = Power() / FX, r = FX;
        if (e < 0 || e > 60) { EvalBad = TRUE; return 0; }
        while (e--) { r = r / 1000 * (b / 1000); if (r > 9000000000000000LL / 1000) { EvalBad = TRUE; break; } }
        return r;
    }
    return b;
}
static LONGLONG Term(VOID)
{
    LONGLONG v = Power();
    for (;;) {
        Skip();
        CHAR op = *Ep;
        if (op != '*' && op != '/' && op != 'x' && op != '%') return v;
        Ep++;
        LONGLONG r = Power();
        if (op == '*' || op == 'x') {
            /* v * r / FX without overflowing: split r */
            LONGLONG hi = r / FX, lo = r % FX;
            v = v * hi + v / 1000 * lo / 1000;
        } else {
            if (!r) { EvalBad = TRUE; return 0; }
            if (op == '%') v = v % r;
            else {
                LONGLONG q = v / r, rem = v % r, f = 0;
                for (int k = 0; k < 6; k++) { rem *= 10; f = f * 10 + rem / r; rem %= r; }
                v = q * FX + f;
            }
        }
    }
}
static LONGLONG Expr(VOID)
{
    LONGLONG v = Term();
    for (;;) {
        Skip();
        if (*Ep == '+') { Ep++; v += Term(); }
        else if (*Ep == '-') { Ep++; v -= Term(); }
        else return v;
    }
}

/* "= 1.4" when the text is a sum */
static BOOLEAN Calculate(PCSTR Text, PCHAR Out, ULONG Size)
{
    BOOLEAN op = FALSE, digit = FALSE;
    for (PCSTR p = Text; *p; p++) {
        if (*p >= '0' && *p <= '9') digit = TRUE;
        else if (strchr("+-*/x%^()", *p)) { if (*p != '(' && *p != ')') op = TRUE; }
        else if (*p != ' ' && *p != '.') return FALSE;
    }
    if (!op || !digit) return FALSE;
    Ep = Text;
    EvalBad = FALSE;
    LONGLONG v = Expr();
    Skip();
    if (EvalBad || *Ep) return FALSE;
    BOOLEAN neg = v < 0;
    if (neg) v = -v;
    LONGLONG ip = v / FX, fp = v % FX;
    CHAR frac[8] = "";
    if (fp) {
        _snprintf(frac, sizeof(frac), ".%06lld", fp);
        for (int k = 6; k > 0 && frac[k] == '0'; k--) frac[k] = 0;
    }
    _snprintf(Out, Size, "%s%lld%s", neg ? "-" : "", ip, frac);
    return TRUE;
}

/* ------------------------------------------------------------ results */
enum { RK_PROGRAM, RK_SETTING, RK_FOLDER, RK_FILE, RK_CALC, RK_WEB };
#define RES_MAX 9
typedef struct { UCHAR Kind; const SH_PROGRAM *Prog; WCHAR Path[260]; CHAR Title[96]; CHAR Sub[120]; } RESULT;
static RESULT Res[RES_MAX];
static int ResCount, Sel;
static SH_EDIT Query;

static BOOLEAN Matches(PCSTR Hay, PCSTR Needle) { return SmMatch(Hay, Needle); }

static VOID Narrow(PCWSTR In, PCHAR Out, ULONG Size)
{
    ULONG n = 0;
    while (*In && n + 1 < Size) { *Out++ = *In < 128 ? (CHAR)*In : '?'; In++; n++; }
    *Out = 0;
}

/* how well a name matches: 3 the start of it, 2 the start of a word, 1 somewhere, 0 not */
static int Score(PCSTR Name, PCSTR Q)
{
    SIZE_T n = strlen(Q);
    if (!n || !Matches(Name, Q)) return 0;
    if (!_strnicmp(Name, Q, n)) return 3;
    for (PCSTR p = Name; *p; p++) if ((*p == ' ' || *p == '-' || *p == '_' || *p == '.') && !_strnicmp(p + 1, Q, n)) return 2;
    return 1;
}

static VOID Find(VOID)
{
    ResCount = 0;
    Sel = 0;
    PCSTR q = Query.Text;
    while (*q == ' ') q++;
    if (!*q) return;
    CHAR calc[40];
    if (Calculate(q, calc, sizeof(calc))) {
        RESULT *r = &Res[ResCount++];
        memset(r, 0, sizeof(*r));
        r->Kind = RK_CALC;
        _snprintf(r->Title, sizeof(r->Title), "= %s", calc);
        strcpy(r->Sub, "Calculator - Enter copies the answer");
    }
    /* programs and settings, best matches first */
    for (int want = 3; want >= 1 && ResCount < 5; want--)
        for (ULONG i = 0; i < ShProgramCount && ResCount < 5; i++) {
            const SH_PROGRAM *p = &ShPrograms[i];
            if (p->DiscOnly && !KeHasBootOption("/BOOTMEDIA=CD")) continue;
            int s = MAX(Score(p->Name, q), Score(p->Exe, q) ? 1 : 0);
            if (s != want) continue;
            RESULT *r = &Res[ResCount++];
            memset(r, 0, sizeof(*r));
            r->Kind = p->Category == PC_CONTROL ? RK_SETTING : RK_PROGRAM;
            r->Prog = p;
            strncpy(r->Title, p->Name, sizeof(r->Title) - 1);
            strncpy(r->Sub, p->Description ? p->Description : "", sizeof(r->Sub) - 1);
        }
    /* files and folders */
    TakeIndex();
    for (int want = 3; want >= 1; want--)
        for (ULONG i = 0; i < IdxCount && ResCount < RES_MAX - 1; i++) {
            CHAR name[128];
            Narrow(Idx[i].Path + Idx[i].NameAt, name, sizeof(name));
            if (Score(name, q) != want) continue;
            RESULT *r = &Res[ResCount++];
            memset(r, 0, sizeof(*r));
            r->Kind = Idx[i].Dir ? RK_FOLDER : RK_FILE;
            wcsncpy(r->Path, Idx[i].Path, 259);
            strncpy(r->Title, name, sizeof(r->Title) - 1);
            SIZE_T tl = strlen(r->Title);
            if (tl > 4 && !_stricmp(r->Title + tl - 4, ".lnk")) r->Title[tl - 4] = 0;      /* shortcuts show their name */
            WCHAR dir[260];
            wcsncpy(dir, Idx[i].Path, 259);
            dir[Idx[i].NameAt ? Idx[i].NameAt - 1 : 0] = 0;
            Narrow(dir, r->Sub, sizeof(r->Sub));
        }
    RESULT *r = &Res[ResCount++];
    memset(r, 0, sizeof(*r));
    r->Kind = RK_WEB;
    _snprintf(r->Title, sizeof(r->Title), "Search the web for \"%s\"", q);
    strcpy(r->Sub, "Opens Apex Thundershock");
}

static PAPXIMAGE IconOf(const RESULT *r)
{
    switch (r->Kind) {
    case RK_PROGRAM: case RK_SETTING: return r->Prog && r->Prog->Icon && *r->Prog->Icon ? *r->Prog->Icon : ShIcons.Setup;
    case RK_FOLDER: { int uf = ShWhichUserFolder(r->Path); return uf >= 0 ? ShUserFolderIcon((ULONG)uf, TRUE) : ShIcons.Folder; }
    case RK_CALC: return ShIcons.Cmd;
    case RK_WEB: return ShIcons.Browser;
    }
    PCWSTR name = r->Path;
    for (PCWSTR p = r->Path; *p; p++) if (*p == '\\') name = p + 1;
    if (ShIsTextFileName(name)) return ShIcons.Txt;
    if (ShIsPictureFileName(name)) return ShIcons.Picture;
    if (ShIsAudioFileName(name)) return ShIcons.Media;
    SIZE_T n = wcslen(name);
    if (n > 4 && !_wcsicmp(name + n - 4, L".exe")) return ShIcons.Setup;
    if (n > 4 && !_wcsicmp(name + n - 4, L".zip") && ShIcons.Zip) return ShIcons.Zip;
    if (n > 4 && !_wcsicmp(name + n - 4, L".lnk")) return ShShortcutIcon(r->Path, TRUE);
    return ShIcons.Doc;
}

static PCSTR KindName(UCHAR k)
{
    static const PCSTR names[] = { "Program", "Setting", "Folder", "File", "Calculator", "Web" };
    return names[k];
}

/* ------------------------------------------------------------ the window */
#define PANEL_W 640
#define BOX_H 56
#define ROW_H 48
enum { SR_ROW0 = 100 };

static RECT RowRect(RECT c, int i) { return MakeRect(c.left + 8, c.top + BOX_H + 8 + i * ROW_H, c.right - c.left - 16, ROW_H); }

static VOID Resize(VOID)
{
    LONG h = BOX_H + (ResCount ? 16 + ResCount * ROW_H : 0) + (ResCount ? 0 : 0);
    RECT r = SearchWindow.Rect;
    if (r.bottom - r.top != h) {
        ShInvalidate(InflateRectR(r, 16));
        SearchWindow.Rect.bottom = r.top + h;
        ShInvalidate(InflateRectR(SearchWindow.Rect, 16));
    }
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    BOOLEAN dk = ShDarkApps || ShStyle == STYLE_FLUENT || ShStyle == STYLE_METRO;
    ULONG bg = dk ? RGB(36, 38, 44) : RGB(248, 249, 251), fg = dk ? RGB(240, 242, 246) : RGB(24, 26, 30),
          dim = dk ? RGB(150, 156, 168) : RGB(104, 110, 122), hi = dk ? RGB(52, 92, 160) : RGB(204, 224, 250),
          line = dk ? RGB(64, 66, 74) : RGB(214, 218, 226);
    GdiRoundRect(s, c, 10, bg, bg);
    GdiRoundFrame(s, c, 10, line);
    /* the magnifying glass */
    LONG gx = c.left + 26, gy = c.top + BOX_H / 2 - 2;
    for (int a = 0; a < 360; a += 6) {
        static const SHORT sn[] = { 0, 105, 208, 309, 407, 500, 588, 669, 743, 809, 866, 914, 951, 978, 995, 1000 };
        int q = a % 90, i = q / 6, sv = sn[i], cv = sn[15 - i];
        LONG dx, dy;
        switch (a / 90) { case 0: dx = cv; dy = sv; break; case 1: dx = -sv; dy = cv; break; case 2: dx = -cv; dy = -sv; break; default: dx = sv; dy = -cv; }
        GdiFillRect(s, MakeRect(gx + dx * 8 / 1000, gy + dy * 8 / 1000, 2, 2), dim);
    }
    for (int k = 0; k < 7; k++) GdiFillRect(s, MakeRect(gx + 6 + k, gy + 6 + k, 3, 2), dim);
    RECT box = MakeRect(c.left + 48, c.top + 10, c.right - c.left - 60, BOX_H - 20);
    if (!Query.Len) FontDraw(s, Apxw.FontDisplay, box.left + 2, box.top + 28, "Apex Search", dim);
    else {
        ULONG caretOn = (KeQueryTickCount() / 500) & 1;
        LONG tw = FontDrawFit(s, Apxw.FontDisplay, box.left + 2, box.top + 28, Query.Text, fg, box.right - box.left - 4);
        UNREFERENCED_PARAMETER(tw);
        CHAR upto[260];
        memcpy(upto, Query.Text, Query.Caret);
        upto[Query.Caret] = 0;
        LONG cx = box.left + 2 + FontMeasure(Apxw.FontDisplay, upto);
        if (caretOn) GdiFillRect(s, MakeRect(cx, box.top + 4, 2, 30), fg);
    }
    if (!Query.Len) FontDraw(s, Apxw.FontSmall, c.right - 220, c.top + BOX_H / 2 + 5, Indexing ? "Indexing your files..." : "Programs, settings, files and sums", dim);
    if (!ResCount) return;
    GdiFillRect(s, MakeRect(c.left + 1, c.top + BOX_H, c.right - c.left - 2, 1), line);
    for (int i = 0; i < ResCount; i++) {
        RECT r = RowRect(c, i);
        if (i == Sel) GdiRoundRect(s, r, 6, hi, hi);
        else if (w->Hot == SR_ROW0 + i) GdiRoundRect(s, r, 6, dk ? RGB(48, 50, 58) : RGB(234, 238, 244), dk ? RGB(48, 50, 58) : RGB(234, 238, 244));
        PAPXIMAGE ic = IconOf(&Res[i]);
        if (ic) GdiDrawImageScaled(s, ic, MakeRect(r.left + 10, r.top + 8, 32, 32), 255);
        LONG kw = FontMeasure(Apxw.FontSmall, KindName(Res[i].Kind));
        FontDrawFit(s, Apxw.FontUiBold, r.left + 52, r.top + 20, Res[i].Title, fg, r.right - r.left - 72 - kw);
        FontDrawFit(s, Apxw.FontSmall, r.left + 52, r.top + 38, Res[i].Sub, dim, r.right - r.left - 72 - kw);
        FontDraw(s, Apxw.FontSmall, r.right - 12 - kw, r.top + 28, KindName(Res[i].Kind), dim);
    }
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < ResCount; i++) { RECT r = RowRect(c, i); if (PtInRect(&r, x, y)) return SR_ROW0 + i; }
    return 0;
}

static VOID Activate(PSHWINDOW w, int i)
{
    if (i < 0 || i >= ResCount) return;
    RESULT r = Res[i];
    CHAR q[260];
    strcpy(q, Query.Text);
    ShCloseWindow(w);
    switch (r.Kind) {
    case RK_PROGRAM: case RK_SETTING: ShLaunchProgram(r.Prog); break;
    case RK_FOLDER: ExplorerOpenFolder(r.Path); break;
    case RK_FILE: ShOpenPath(NULL, r.Path); break;
    case RK_CALC: ShSetClipboardText(r.Title + 2, (ULONG)strlen(r.Title + 2)); ShNotify("Apex Search", "The answer is on the clipboard."); break;
    case RK_WEB: {
        CHAR cmd[600];
        ULONG n = (ULONG)_snprintf(cmd, sizeof(cmd), "thundershock.exe https://html.duckduckgo.com/html/?q=");
        for (PCSTR p = q; *p && n + 4 < sizeof(cmd); p++) {
            UCHAR ch = (UCHAR)*p;
            if ((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.') cmd[n++] = (CHAR)ch;
            else if (ch == ' ') cmd[n++] = '+';
            else n += (ULONG)_snprintf(cmd + n, sizeof(cmd) - n, "%%%02X", ch);
        }
        cmd[n] = 0;
        ShLaunch(cmd);
        break;
    }
    }
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= SR_ROW0 && id < SR_ROW0 + RES_MAX) Activate(w, id - SR_ROW0);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) { ShCloseWindow(w); return; }
    if (k->Code == 0x1C) { Activate(w, Sel); return; }
    if (k->E0 && k->Code == 0x48) { if (Sel > 0) Sel--; ShInvalidateWindow(w); return; }
    if (k->E0 && k->Code == 0x50) { if (Sel + 1 < ResCount) Sel++; ShInvalidateWindow(w); return; }
    if (k->Code == 0x0F && !k->E0) { if (ResCount) Sel = (Sel + (k->Shift ? ResCount - 1 : 1)) % ResCount; ShInvalidateWindow(w); return; }
    CHAR before[260];
    strcpy(before, Query.Text);
    if (ShEditKey(&Query, k)) {
        if (strcmp(before, Query.Text)) Find();
        Resize();
        ShInvalidateWindow(w);
    }
}

static VOID Tick(PSHWINDOW w)
{
    static ULONGLONG lastBlink;
    if (w->Open && !ShIsActive(w)) { ShCloseWindow(w); return; }
    ULONGLONG now = KeQueryTickCount();
    if (now / 500 != lastBlink) { lastBlink = now / 500; ShInvalidate(MakeRect(w->Rect.left, w->Rect.top, w->Rect.right - w->Rect.left, BOX_H)); }
    static BOOLEAN wasIndexing;
    if (wasIndexing && !Indexing && Query.Len) { Find(); Resize(); ShInvalidateWindow(w); }
    wasIndexing = Indexing;
}

VOID ShShowSearch(VOID)
{
    if (SearchWindow.Open) { ShCloseWindow(&SearchWindow); return; }
    ShEditSet(&Query, "", FALSE);
    ResCount = 0;
    LONG W = Apxw.Width, H = Apxw.Height, pw = MIN(PANEL_W, W - 40);
    SearchWindow.Rect = MakeRect((W - pw) / 2, H / 5, pw, BOX_H);
    Reindex();
    ShOpenWindow(&SearchWindow);
}

VOID SearchInitialize(VOID)
{
    SHWINDOW *w = &SearchWindow;
    w->Title = "Apex Search";
    w->Dialog = TRUE;
    w->Frameless = TRUE;
    w->FixedSize = TRUE;
    w->Rect = MakeRect(200, 150, PANEL_W, BOX_H);
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Key = Key;
    w->Tick = Tick;
}
