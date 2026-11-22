/*
 * logon.c - the Welcome screen: a tile for each account, a password box,
 * "Switch User", and Restart / Shut down in the corner. It also shows the
 * locked screen (Win+L) and the "Welcome" / "Logging off" moments between.
 *
 * shell.c paints it instead of the desktop while it's up and sends it the
 * keyboard and mouse.
 */
#include "shell.h"
#include "fp_codec.h"

enum { LG_PW = 1, LG_GO, LG_SWITCH, LG_RESTART, LG_SHUTDOWN, LG_PIC, LG_TILE = 100 };

#define TILE_W  150
#define TILE_H  176
#define TILE_GAP 20

static ULONG Mode;
static LONG SW, SH;
static int Chosen = -1;             /* the account whose password box is showing */
static int Hot, Focus = 0;          /* Focus: keyboard tile in the list */
static SH_EDIT Pw;
static CHAR Error[96];
static PCSTR Message;               /* "Welcome", "Logging off..." */
static BOOLEAN Busy;                /* a ring of dots spins beside the message, like Windows 7's */

static BOOLEAN ListView(VOID) { return Chosen < 0; }

/* ------------------------------------------------------------ layout */
static RECT TileRect(int i)
{
    LONG n = (LONG)ShAccountCount;
    LONG total = n * TILE_W + (n - 1) * TILE_GAP;
    return MakeRect(SW / 2 - total / 2 + i * (TILE_W + TILE_GAP), SH / 2 - 120, TILE_W, TILE_H);
}
static RECT BigPicRect(VOID) { return MakeRect(SW / 2 - 64, SH / 2 - 170, 128, 128); }
static RECT PwRect(VOID) { return MakeRect(SW / 2 - 116, SH / 2 + 44, 220, 30); }
static RECT GoRect(VOID)
{
    if (!ShAccountHasPassword(Chosen)) return MakeRect(SW / 2 - 15, SH / 2 + 44, 30, 30);
    return MakeRect(SW / 2 + 110, SH / 2 + 44, 30, 30);
}
static RECT SwitchRect(VOID) { return MakeRect(SW / 2 - 64, SH / 2 + 126, 128, 30); }
static RECT RestartRect(VOID) { return MakeRect(SW - 222, SH - 52, 100, 30); }
static RECT ShutRect(VOID) { return MakeRect(SW - 116, SH - 52, 100, 30); }
static BOOLEAN ShowSwitch(VOID) { return !ListView() && (ShAccountCount > 1 || Mode != LOGON_WELCOME); }

/* ------------------------------------------------------------ painting */
/* The Welcome screen's own picture (\SystemRoot\WEB\LOGON.JPG, like Windows 7's logon background):
   made at 16:10, cropped to the screen's shape and scaled to its size, again when the size changes */
static PVOID PicData;
static ULONG PicSize;
static BOOLEAN PicTried;
static PSURFACE Pic;

static PSURFACE LogonPicture(VOID)
{
    if (Pic && Pic->Width == SW && Pic->Height == SH) return Pic;
    if (Pic) { GdiFreeSurface(Pic); Pic = NULL; }
    if (!PicTried) {
        PicTried = TRUE;
        NTSTATUS st = IoReadWholeFile(L"\\SystemRoot\\WEB\\LOGON.JPG", &PicData, &PicSize);
        if (!NT_SUCCESS(st)) { PicData = NULL; DbgPrint("Logon: no WEB\\LOGON.JPG (%x)\n", st); }
    }
    if (PicData) {
        Pic = ImgDecodePictureCover(PicData, PicSize, SW, SH);
        if (!Pic) DbgPrint("Logon: LOGON.JPG can't be read (%s)\n", ApxImageError());
    }
    return Pic;
}

static VOID Background(PSURFACE s)
{
    PSURFACE pic = LogonPicture();
    if (pic) GdiCopySurface(s, pic, MakeRect(0, 0, SW, SH));
    else {                                       /* no picture: the blurred desktop background, darkened */
        if (Apxw.WallBlur) GdiCopySurface(s, Apxw.WallBlur, MakeRect(0, 0, SW, SH));
        else GdiFillRect(s, MakeRect(0, 0, SW, SH), RGB(10, 40, 90));
        GdiGradientRect(s, MakeRect(0, 0, SW, SH), ARGB(150, 4, 24, 60), ARGB(190, 2, 10, 30));
        GdiSoftGlow(s, SW / 2, SH / 2 - 60, SW / 3, ARGB(50, 60, 150, 255));
    }
    /* the brand along the bottom, like Windows 7's: the orb and "ApexOS Ultimate" */
    PCSTR brand = ShEditionName();
    LONG bw = 40 + FontMeasure(Apxw.FontDisplay, brand);
    LONG bx = SW / 2 - bw / 2, by = SH - 58;
    GdiSoftGlow(s, SW / 2, by + 16, bw * 3 / 4, ARGB(40, 90, 170, 255));
    GdiDrawImageScaled(s, Apxw.Orb, MakeRect(bx, by, 32, 32), 255);
    FontDrawGlow(s, Apxw.FontDisplay, bx + 40, by + 26, brand, RGB(240, 248, 255), ARGB(110, 0, 20, 60));
}

static VOID Picture(PSURFACE s, RECT r, int Account, BOOLEAN Hot)
{
    RECT f = InflateRectR(r, 6);
    GdiRoundRect(s, f, 8, ARGB(Hot ? 150 : 90, 255, 255, 255), ARGB(Hot ? 90 : 40, 255, 255, 255));
    GdiRoundFrame(s, f, 8, ARGB(Hot ? 230 : 140, 255, 255, 255));
    GdiDrawImageScaled(s, ShUserPicture(ShAccounts[Account].Picture), r, 255);
}

static VOID CenterText(PSURFACE s, PAPXFONT f, LONG y, PCSTR t, ULONG c)
{
    FontDraw(s, f, SW / 2 - FontMeasure(f, t) / 2, y, t, c);
}

static VOID GlassButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    GdiRoundRect(s, r, 4, ARGB(Hot ? 120 : 70, 255, 255, 255), ARGB(Hot ? 70 : 30, 255, 255, 255));
    GdiRoundFrame(s, r, 4, ARGB(Hot ? 220 : 140, 255, 255, 255));
    LONG w = FontMeasure(Apxw.FontUi, Text);
    FontDraw(s, Apxw.FontUi, (r.left + r.right) / 2 - w / 2, r.top + (r.bottom - r.top) / 2 + 5, Text, RGB(255, 255, 255));
}

VOID LogonPaint(PSURFACE s, LONG W, LONG H)
{
    SW = W; SH = H;
    Background(s);
    if (Message) {
        LONG tw = FontMeasure(Apxw.FontDisplay, Message), sp = Busy ? 40 : 0;
        LONG x = SW / 2 - (tw + sp) / 2;
        FontDrawGlow(s, Apxw.FontDisplay, x + sp, SH / 2 + 8, Message, RGB(255, 255, 255), ARGB(90, 0, 20, 60));
        if (Busy) {
            /* eight dots round a ring, the bright one going round, a trail fading behind it */
            LONG cx = x + 12, cy = SH / 2 - 2;
            ULONG lead = (ULONG)(ShTicks() / 90) % 8;
            for (ULONG i = 0; i < 8; i++) {
                ULONG age = (lead + 8 - i) % 8;
                ULONG a = age == 0 ? 255 : age < 4 ? 210 - age * 45 : 50;
                LONG px = cx + 10 * GdiCos((LONG)i * 128) / 4096, py = cy + 10 * GdiSin((LONG)i * 128) / 4096;
                GdiRoundRect(s, MakeRect(px - 2, py - 2, 5, 5), 2, ARGB(a, 255, 255, 255), ARGB(a, 200, 230, 255));
            }
        }
        return;
    }
    if (ListView()) {
        for (ULONG i = 0; i < ShAccountCount; i++) {
            RECT t = TileRect((int)i);
            BOOLEAN hot = Hot == LG_TILE + (int)i || Focus == (int)i;
            if (hot) GdiRoundRect(s, t, 6, ARGB(40, 255, 255, 255), ARGB(20, 255, 255, 255));
            Picture(s, MakeRect(t.left + 27, t.top + 12, 96, 96), (int)i, hot);
            LONG w = FontMeasure(Apxw.FontUiBold, ShAccounts[i].Name);
            FontDrawFit(s, Apxw.FontUiBold, t.left + MAX(4, (TILE_W - w) / 2), t.top + 138, ShAccounts[i].Name, RGB(255, 255, 255), TILE_W - 8);
            PCSTR sub = (int)i == ShCurrentAccount && Mode != LOGON_WELCOME ? "Signed in" : ShAccounts[i].Admin ? "Administrator" : "Standard user";
            w = FontMeasure(Apxw.FontSmall, sub);
            FontDraw(s, Apxw.FontSmall, t.left + (TILE_W - w) / 2, t.top + 158, sub, RGB(190, 210, 235));
        }
        CenterText(s, Apxw.FontUi, SH / 2 - 160, Mode == LOGON_SWITCH ? "Pick who wants to use the computer" : "Click your name to begin", RGB(220, 232, 248));
    } else {
        Picture(s, BigPicRect(), Chosen, Hot == LG_PIC);
        CenterText(s, Apxw.FontDisplay, SH / 2 + 2, ShAccounts[Chosen].Name, RGB(255, 255, 255));
        if (Mode == LOGON_LOCKED) CenterText(s, Apxw.FontUi, SH / 2 + 26, "Locked", RGB(190, 210, 235));
        if (ShAccountHasPassword(Chosen)) {
            RECT p = PwRect();
            ShEditPaint(s, p, &Pw, TRUE, TRUE);
            if (!Pw.Len) FontDraw(s, Apxw.FontUi, p.left + 8, p.top + 20, "Password", RGB(140, 144, 152));
        }
        RECT g = GoRect();
        BOOLEAN gh = Hot == LG_GO;
        GdiRoundRect(s, g, 15, gh ? RGB(80, 170, 255) : RGB(40, 130, 230), gh ? RGB(30, 110, 220) : RGB(16, 80, 180));
        GdiRoundFrame(s, g, 15, ARGB(200, 255, 255, 255));
        for (LONG i = 0; i < 6; i++) GdiFillRect(s, MakeRect(g.left + 12 + i, g.top + 9 + i, 2, 12 - 2 * i), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(g.left + 7, g.top + 14, 7, 2), RGB(255, 255, 255));
        if (Error[0]) CenterText(s, Apxw.FontUi, SH / 2 + 100, Error, RGB(255, 200, 190));
        if (ShowSwitch()) GlassButton(s, SwitchRect(), "Switch User", Hot == LG_SWITCH);
    }
    if (Mode == LOGON_WELCOME) {
        GlassButton(s, RestartRect(), "Restart", Hot == LG_RESTART);
        GlassButton(s, ShutRect(), "Shut down", Hot == LG_SHUTDOWN);
    }
}

/* ------------------------------------------------------------ input */
static int HitTest(LONG x, LONG y)
{
    RECT r;
    if (Message) return 0;
    if (Mode == LOGON_WELCOME) {
        r = RestartRect(); if (PtInRect(&r, x, y)) return LG_RESTART;
        r = ShutRect(); if (PtInRect(&r, x, y)) return LG_SHUTDOWN;
    }
    if (ListView()) {
        for (ULONG i = 0; i < ShAccountCount; i++) { r = TileRect((int)i); if (PtInRect(&r, x, y)) return LG_TILE + (int)i; }
        return 0;
    }
    r = BigPicRect(); if (PtInRect(&r, x, y)) return LG_PIC;
    r = GoRect(); if (PtInRect(&r, x, y)) return LG_GO;
    if (ShAccountHasPassword(Chosen)) { r = PwRect(); if (PtInRect(&r, x, y)) return LG_PW; }
    if (ShowSwitch()) { r = SwitchRect(); if (PtInRect(&r, x, y)) return LG_SWITCH; }
    return 0;
}

static VOID Redraw(VOID) { ShInvalidate(MakeRect(0, 0, SW, SH)); }

static VOID Choose(int i)
{
    Chosen = i;
    Error[0] = 0;
    ShEditSet(&Pw, "", FALSE);
    Pw.Password = TRUE;
    Redraw();
}

static VOID Submit(VOID)
{
    if (Chosen < 0) return;
    if (!ShCheckPassword(Chosen, Pw.Text)) {
        strcpy(Error, "The password is incorrect. Try again.");
        ShEditSet(&Pw, "", FALSE);
        ShPlaySound(SND_CRITICAL);
        Redraw();
        return;
    }
    int who = Chosen;
    ShEditSet(&Pw, "", FALSE);
    ShLogonFinished(who);
}

static VOID BackToList(VOID)
{
    Focus = Chosen >= 0 ? Chosen : 0;
    Chosen = -1;
    Error[0] = 0;
    Redraw();
}

VOID LogonBegin(ULONG M, LONG W, LONG H)
{
    Mode = M;
    SW = W; SH = H;
    Message = NULL;
    Hot = 0;
    Error[0] = 0;
    ShEditSet(&Pw, "", FALSE);
    Pw.Password = TRUE;
    Chosen = -1;
    Focus = ShCurrentAccount >= 0 ? ShCurrentAccount : 0;
    if (M == LOGON_LOCKED && ShCurrentAccount >= 0) Chosen = ShCurrentAccount;
    else if (ShAccountCount == 1) Chosen = 0;            /* one account: straight to its password */
    Redraw();
}

VOID LogonSetMessage(PCSTR Text) { Message = Text; Redraw(); }
VOID LogonSetBusy(BOOLEAN B) { Busy = B; Redraw(); }

RECT LogonSpinnerRect(VOID)
{
    LONG tw = Message ? FontMeasure(Apxw.FontDisplay, Message) : 0;
    LONG x = SW / 2 - (tw + 40) / 2;
    return MakeRect(x - 4, SH / 2 - 18, 34, 34);
}

VOID LogonMouse(LONG x, LONG y, BOOLEAN Down)
{
    int h = HitTest(x, y);
    if (h != Hot) { Hot = h; Redraw(); }
    if (!Down) return;
    if (h >= LG_TILE) {
        int i = h - LG_TILE;
        if (!ShAccountHasPassword(i)) ShLogonFinished(i);
        else Choose(i);
        return;
    }
    switch (h) {
    case LG_PIC: case LG_GO:
        Submit();
        break;
    case LG_PW: ShEditClick(&Pw, PwRect(), x); Redraw(); break;
    case LG_SWITCH: if (Mode == LOGON_LOCKED) Mode = LOGON_SWITCH; BackToList(); break;
    case LG_RESTART: ShLogonPower(SM_CMD_RESTART); break;
    case LG_SHUTDOWN: ShLogonPower(SM_CMD_SHUTDOWN); break;
    }
}

VOID LogonKey(PKEY_EVENT k)
{
    if (Message) return;
    if (ListView()) {
        int n = (int)ShAccountCount;
        if (k->E0 && (k->Code == 0x4B || k->Code == 0x4D)) { Focus = (Focus + (k->Code == 0x4D ? 1 : -1) + n) % n; Redraw(); }
        else if (k->Code == 0x1C && Focus < n) {
            if (!ShAccountHasPassword(Focus)) ShLogonFinished(Focus);
            else Choose(Focus);
        }
        return;
    }
    if (k->Code == 0x1C) { Submit(); return; }
    if (k->Code == 0x01 && !k->E0) {
        if (ShowSwitch()) { if (Mode == LOGON_LOCKED) Mode = LOGON_SWITCH; BackToList(); }
        return;
    }
    if (ShAccountHasPassword(Chosen) && ShEditKey(&Pw, k)) { Error[0] = 0; Redraw(); }
}
