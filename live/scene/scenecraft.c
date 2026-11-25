/*
 * scenecraft.c - SceneCraft's window: the menus, the header (the SceneCraft pill, the script's
 * title, the beat count), the NEW BEAT panel on the left and the script on the right.
 */
#include "scenecraft.h"

PSURFACE ScSymbol(int Index, LONG Size);    /* symbols.c */

/* ================================================================ the script */
enum { T_DIALOGUE, T_SCENE };
typedef struct { LONG Id; int Type; PCHAR Character, Line, Scene; } BEAT;
#define MAX_BEATS 2000
static BEAT Beats[MAX_BEATS];
static ULONG BeatCount;
static LONG NextId = 1, EditingId;          /* EditingId 0: adding */
static int CurType = T_DIALOGUE;
static WCHAR CurrentFile[260];
static BOOLEAN Modified;

static SHWINDOW Win;
static PAPXIMAGE Icon, IconSmall;
static LV_SETTINGS Ini;
static ULONG SkinIx;
static SH_EDIT TitleEdit, CharEdit;
static OFC_TEXT LineBox, SceneBox;
enum { FOC_TITLE, FOC_CHAR, FOC_LINE, FOC_SCENE };
static int Focus = FOC_CHAR;
static LONG Scroll;                         /* the script, pixels down */
static ULONG HintUntil;                     /* "Fill in all fields", for a moment */

static const SC_SKIN *S(VOID) { return &ScSkins[SkinIx < ScSkinCount ? SkinIx : 0]; }

static VOID FreeBeat(BEAT *b) { if (b->Character) ExFreePool(b->Character); if (b->Line) ExFreePool(b->Line); if (b->Scene) ExFreePool(b->Scene); memset(b, 0, sizeof(*b)); }
static VOID ClearScript(VOID) { for (ULONG i = 0; i < BeatCount; i++) FreeBeat(&Beats[i]); BeatCount = 0; NextId = 1; }

static VOID SetTitle(VOID)
{
    static CHAR t[200];
    CHAR leaf[120] = "";
    if (CurrentFile[0]) OfcLeafUtf8(CurrentFile, leaf, sizeof(leaf));
    PCHAR dot = strrchr(leaf, '.');
    if (dot) *dot = 0;
    if (leaf[0]) _snprintf(t, sizeof(t), "SceneCraft - %s%s", leaf, Modified ? " *" : "");
    else _snprintf(t, sizeof(t), "SceneCraft%s", Modified ? " *" : "");
    Win.Title = t;
    ShInvalidateTaskbar();
}

static VOID Changed(VOID) { if (!Modified) { Modified = TRUE; SetTitle(); } }

/* ================================================================ drawing helpers */
static VOID Grad(PSURFACE s, RECT r, LONG Radius, const SC_GRAD *g)
{
    if (RectEmpty(&r) || !g->N) return;
    GDI_GRADIENT G;
    memset(&G, 0, sizeof(G));
    G.Angle = 180;
    G.Count = MAX(g->N, 2);
    for (int i = 0; i < G.Count; i++) { int k = MIN(i, g->N - 1); G.Color[i] = g->C[k]; G.Pos[i] = g->N == 1 ? (SHORT)(i * 1000) : (SHORT)g->O[k]; }
    GdiGradient(s, r, Radius, &G);
}

/* a frame whose colour fades from Top to Bottom */
static VOID Frame2(PSURFACE s, RECT r, LONG Radius, ULONG Top, ULONG Bottom)
{
    if (Top == Bottom) { GdiRoundFrame(s, r, Radius, Top); return; }
    RECT clip = s->Clip, a = MakeRect(r.left, r.top, r.right - r.left, (r.bottom - r.top) / 2), b = MakeRect(r.left, a.bottom, r.right - r.left, r.bottom - a.bottom), in;
    if (IntersectRect(&in, &clip, &a)) { GdiSetClip(s, &in); GdiRoundFrame(s, r, Radius, Top); }
    if (IntersectRect(&in, &clip, &b)) { GdiSetClip(s, &in); GdiRoundFrame(s, r, Radius, Bottom); }
    GdiSetClip(s, &clip);
}

static VOID Gloss(PSURFACE s, RECT r, LONG Radius, ULONG Top, ULONG Bottom)
{
    if (!(S()->Flags & F_GLOSS) || (!(Top >> 24) && !(Bottom >> 24))) return;
    GdiRoundRect(s, MakeRect(r.left + 2, r.top + 2, r.right - r.left - 4, (r.bottom - r.top) / 2), MAX(Radius - 2, 0), Top, Bottom);
}

static VOID Button(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Primary, BOOLEAN Hot, BOOLEAN Pressed)
{
    const SC_SKIN *k = S();
    LONG rad = MIN(k->Radius[R_BTN], (r.bottom - r.top) / 2);
    Grad(s, r, rad, &k->G[Primary ? SG_PRIMARY : SG_SECONDARY]);
    if (Hot) GdiRoundRect(s, r, rad, Pressed ? 0x30000000 : 0x28FFFFFF, Pressed ? 0x30000000 : 0x10FFFFFF);
    Frame2(s, r, rad, k->K[Primary ? K_PRITOP : K_SECTOP], k->K[Primary ? K_PRIBOT : K_SECBOT]);
    LONG tw = FontMeasure(Apxw.FontUiBold, Text);
    FontDraw(s, Apxw.FontUiBold, (r.left + r.right - tw) / 2, (r.top + r.bottom) / 2 + 5, Text, k->K[Primary ? K_PRIFG : K_SECFG] | 0xFF000000);
}

static VOID RedButton(PSURFACE s, RECT r, PCSTR Text, BOOLEAN Hot)
{
    GdiRoundRect(s, r, MIN(S()->Radius[R_BTN], (r.bottom - r.top) / 2), Hot ? 0xFFFF6060 : 0xFFE04848, Hot ? 0xFFC02828 : 0xFFA81E1E);
    LONG tw = FontMeasure(Apxw.FontUiBold, Text);
    FontDraw(s, Apxw.FontUiBold, (r.left + r.right - tw) / 2, (r.top + r.bottom) / 2 + 5, Text, 0xFFFFFFFF);
}

static VOID TextBoxBack(PSURFACE s, RECT r, BOOLEAN Focused)
{
    const SC_SKIN *k = S();
    LONG rad = k->Radius[R_TEXTBOX];
    Grad(s, r, rad, &k->G[SG_TEXTBOX]);
    GdiRoundFrame(s, r, rad, Focused ? (k->K[K_TBOUTER] | 0xFF000000) : k->K[K_TBOUTER]);
    if (k->K[K_TBINNER] >> 24) GdiRoundFrame(s, InflateRectR(r, -1), MAX(rad - 1, 0), k->K[K_TBINNER]);
    if (Focused) GdiRoundFrame(s, InflateRectR(r, 1), rad + 1, (k->K[K_TBOUTER] & 0xFFFFFF) | 0x50000000);
}

static VOID Glow(PSURFACE s, RECT r, LONG Radius)
{
    ULONG g = S()->K[K_GLOW];
    if (!(g & 0xFFFFFF) && !(g >> 24)) return;
    for (int i = 1; i <= 4; i++) GdiRoundFrame(s, InflateRectR(r, i), Radius + i, ((ULONG)(110 - i * 25) << 24) | (g & 0xFFFFFF));
}

/* the window's background patterns */
static VOID Patterns(PSURFACE s, RECT r)
{
    const SC_SKIN *k = S();
    if (k->Flags & F_SCANLINE) for (LONG y = r.top; y < r.bottom; y += 3) GdiFillRect(s, MakeRect(r.left, y, r.right - r.left, 1), k->K[K_SCANLINE]);
    else if (k->Flags & F_GRID) {
        for (LONG y = r.top; y < r.bottom; y += 40) GdiFillRect(s, MakeRect(r.left, y, r.right - r.left, 1), k->K[K_PATTERN] ? k->K[K_PATTERN] : 0x3000AAFF);
        for (LONG x = r.left; x < r.right; x += 40) GdiFillRect(s, MakeRect(x, r.top, 1, r.bottom - r.top), k->K[K_PATTERN] ? k->K[K_PATTERN] : 0x3000AAFF);
    } else if (!strcmp(k->Name, "Backrooms")) {
        ULONG c = k->K[K_PATTERN];
        for (LONG y = r.top; y < r.bottom; y += 24)
            for (LONG x = r.left; x < r.right; x += 24) { GdiLine(s, x, y + 12, x + 12, y, c); GdiLine(s, x + 12, y, x + 24, y + 12, c); }
    } else if (k->Flags & F_RAYS) {
        LONG cx = (r.left + r.right) / 2, cy = r.top - 40;
        for (int a = 0; a < 512; a += 32) {
            LONG ex = cx + (GdiCos(a + 256) * 2000 >> 12), ey = cy + (GdiSin(a + 256) * 2000 >> 12);
            for (int w = -6; w <= 6; w++) GdiLine(s, cx + w, cy, ex + w * 20, ey, k->K[K_RAY]);
        }
    } else if (k->Flags & F_PATTERN) for (LONG y = r.top; y < r.bottom; y += 3) GdiFillRect(s, MakeRect(r.left, y, r.right - r.left, 1), k->K[K_PATTERN]);
}

/* ================================================================ layout */
enum {
    E_MENU = EL_FIRST,                      /* + 0..2 */
    E_TITLE = 20, E_DIALOGUE, E_SCENETYPE, E_CHAR, E_LINE, E_SCENEBOX, E_ADD, E_CANCEL, E_SCRIPT,
    E_BEAT = 1000,                          /* + beat * 8 + action (0 the card, 1 up, 2 down, 3 edit, 4 delete) */
};
static PCSTR const MenuNames[] = { "File", "Edit", "Options" };
typedef struct { RECT Menu[3], MenuBar, Header, Logo, Title, Pill, Input, Dialogue, SceneType, Char, Line, SceneBox, Add, Cancel, Script; } LAYOUT;

static VOID Layout(RECT c, LAYOUT *L)
{
    const SC_SKIN *k = S();
    memset(L, 0, sizeof(*L));
    L->MenuBar = MakeRect(c.left, c.top, c.right - c.left, 22);
    LONG x = c.left + 2;
    for (int i = 0; i < 3; i++) { LONG w = FontMeasure(Apxw.FontUi, MenuNames[i]) + 16; L->Menu[i] = MakeRect(x, c.top, w, 22); x += w; }
    L->Header = MakeRect(c.left, L->MenuBar.bottom, c.right - c.left, k->HeaderH);
    LONG hy = L->Header.top + (k->HeaderH - 32) / 2;
    L->Logo = MakeRect(c.left + 16, hy, FontMeasure(Apxw.FontUiBold, "SceneCraft") + 28, 32);
    LONG tw = MIN(340, c.right - c.left - 2 * (L->Logo.right - c.left) - 40);
    L->Title = MakeRect((c.left + c.right - tw) / 2, hy, tw, 32);
    L->Pill = MakeRect(c.right - 16 - 96, hy + 3, 96, 26);
    LONG top = L->Header.bottom + 16, bottom = c.bottom - 16;
    L->Input = MakeRect(c.left + 16, top, 300, bottom - top);
    L->Script = MakeRect(L->Input.right + 16, top, c.right - 16 - L->Input.right - 16, bottom - top);
    RECT in = InflateRectR(L->Input, -16);
    L->Dialogue = MakeRect(in.left, in.top + 26, (in.right - in.left - 8) / 2, 30);
    L->SceneType = MakeRect(L->Dialogue.right + 8, in.top + 26, in.right - L->Dialogue.right - 8, 30);
    LONG fy = L->Dialogue.bottom + 16;
    if (CurType == T_DIALOGUE) {
        L->Char = MakeRect(in.left, fy + 18, in.right - in.left, 28);
        L->Line = MakeRect(in.left, L->Char.bottom + 30, in.right - in.left, MAX(80, MIN(180, in.bottom - L->Char.bottom - 30 - 120)));
        fy = L->Line.bottom + 16;
    } else {
        L->SceneBox = MakeRect(in.left, fy + 18, in.right - in.left, MAX(110, MIN(230, in.bottom - fy - 18 - 120)));
        fy = L->SceneBox.bottom + 16;
    }
    L->Add = MakeRect(in.left, fy, in.right - in.left, 34);
    if (EditingId) L->Cancel = MakeRect(in.left, L->Add.bottom + 8, in.right - in.left, 30);
}

/* the cards: their place in the script (before scrolling) */
static LONG CardTextWidth(RECT Script, int Type) { LONG w = MIN(580, Script.right - Script.left - 80) - 32 - 120; return Type == T_DIALOGUE ? MIN(400, w) : w; }

static LONG CardHeight(RECT Script, BEAT *b)
{
    LONG w = CardTextWidth(Script, b->Type);
    if (b->Type == T_SCENE) return 28 + 18 + ShDrawWrapped(NULL, Apxw.FontUi, 0, 0, w, b->Scene, 0, 400) + 4;
    return 28 + 18 + ShDrawWrapped(NULL, Apxw.FontUi, 0, 0, w, b->Line, 0, 400) + 4;
}

static RECT CardRect(RECT Script, ULONG i, LONG *Y)
{
    LONG w = MIN(580, Script.right - Script.left - 80);
    LONG y = *Y + (i == 0 ? 32 : 5);
    LONG h = CardHeight(Script, &Beats[i]);
    *Y = y + h + 5;
    return MakeRect((Script.left + Script.right - w) / 2, y - Scroll, w, h);
}

static RECT ActionRect(RECT Card, int k) { return MakeRect(Card.right - 12 - (4 - (k - 1)) * 28, (Card.top + Card.bottom) / 2 - 12, 24, 24); }

/* a block of wrapped text, each line centred */
static VOID Centred(PSURFACE s, PAPXFONT F, LONG Cx, LONG Baseline, LONG Width, PCSTR Text, ULONG Color)
{
    LONG lh = F->LineHeight + 2;
    for (PCSTR p = Text; *p; ) {
        ULONG n = 0, take = 0, len = (ULONG)strlen(p);
        while (n < len && p[n] != '\n' && FontMeasureN(F, p, n + 1) <= Width) { n++; if (p[n - 1] == ' ') take = n; }
        if (n < len && p[n] != '\n' && take) n = take;
        if (!n && len && p[0] != '\n') n = 1;
        LONG w = FontMeasureN(F, p, n);
        FontDrawN(s, F, Cx - w / 2, Baseline, p, n, Color);
        Baseline += lh;
        p += n;
        while (*p == ' ') p++;
        if (*p == '\n') p++;
    }
}

/* ================================================================ painting */
static VOID PaintScript(PSHWINDOW w, PSURFACE s, RECT r)
{
    const SC_SKIN *k = S();
    LONG rad = 14;
    if (k->Symbol >= 0) GdiRoundRect(s, r, rad, 0xFF000000, 0xFF000000);
    else if (k->Flags & F_SCRIPTBG) GdiRoundRect(s, r, rad, k->K[K_SCRIPTBG] | 0xFF000000, k->K[K_SCRIPTBG] | 0xFF000000);
    else { Grad(s, r, rad, &k->G[SG_PANEL]); Grad(s, InflateRectR(r, -2), rad - 1, &k->G[SG_PANELIN]); }
    Frame2(s, r, rad, k->K[K_PANELTOP], k->K[K_PANELBOT]);
    Glow(s, r, rad);
    RECT clip = s->Clip, in = InflateRectR(r, -2), cl;
    if (!IntersectRect(&cl, &clip, &in)) return;
    GdiSetClip(s, &cl);
    if (k->Symbol >= 0) {
        PSURFACE sym = ScSymbol(k->Symbol, 180);
        if (sym) GdiBlit(s, r.right - 16 - 180, r.bottom - 16 - 180, sym);
    }
    Gloss(s, MakeRect(r.left, r.top, r.right - r.left, 60), rad, k->K[K_HGLOSSTOP] ? (k->K[K_CGLOSSTOP] & 0x7FFFFFFF) : 0, 0);
    if (!BeatCount) {
        LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2 - 30;
        ULONG ic = k->K[K_EMPTYICON] | 0xFF000000;
        GdiRoundRect(s, MakeRect(cx - 40, cy - 40, 80, 80), 40, (ic & 0xFFFFFF) | 0x22000000, (ic & 0xFFFFFF) | 0x22000000);
        GdiRoundFrame(s, MakeRect(cx - 40, cy - 40, 80, 80), 40, (ic & 0xFFFFFF) | 0x66000000);
        /* a pencil */
        for (int t = -2; t <= 2; t++) GdiLine(s, cx - 14 + t, cy + 14, cx + 12 + t, cy - 12, ic);
        GdiLine(s, cx - 17, cy + 17, cx - 13, cy + 13, ic);
        PCSTR a = "Your script starts here", b = "Add your first beat on the left";
        FontDraw(s, Apxw.FontUiBold, cx - FontMeasure(Apxw.FontUiBold, a) / 2, cy + 64, a, k->K[K_EMPTYTITLE] | 0xFF000000);
        FontDraw(s, Apxw.FontUi, cx - FontMeasure(Apxw.FontUi, b) / 2, cy + 84, b, k->K[K_EMPTYSUB] | 0xFF000000);
    }
    LONG y = r.top;
    for (ULONG i = 0; i < BeatCount; i++) {
        BEAT *b = &Beats[i];
        RECT c = CardRect(r, i, &y);
        if (c.bottom < r.top || c.top > r.bottom) continue;
        LONG cr = k->Radius[R_CARD];
        if (k->K[K_SHADOW] >> 24) GdiRoundRect(s, MakeRect(c.left + 1, c.top + 3, c.right - c.left, c.bottom - c.top), cr, (k->K[K_SHADOW] & 0xFFFFFF) | 0x30000000, (k->K[K_SHADOW] & 0xFFFFFF) | 0x10000000);
        Grad(s, c, cr, &k->G[b->Type == T_SCENE ? SG_SCENE : SG_DIALOGUE]);
        if (k->Flags & F_GLOSS) GdiRoundRect(s, MakeRect(c.left + 2, c.top + 2, c.right - c.left - 4, 22), MAX(cr - 2, 0), k->K[K_CGLOSSTOP], k->K[K_CGLOSSBOT]);
        Frame2(s, c, cr, k->K[K_CARDTOP], k->K[K_CARDBOT]);
        if (k->Flags & F_SCANLINE) for (LONG yy = c.top + 1; yy < c.bottom - 1; yy += 3) GdiFillRect(s, MakeRect(c.left + 1, yy, c.right - c.left - 2, 1), 0x30000000);
        LONG tw = CardTextWidth(r, b->Type);
        if (b->Type == T_SCENE) {
            /* a gold bar down the left, the SCENE label, and the description */
            GdiFillRect(s, MakeRect(c.left + 6, c.top + 10, 3, c.bottom - c.top - 20), k->K[K_SCENELABEL] | 0xFF000000);
            FontDraw(s, Apxw.FontSmall, c.left + 18, c.top + 22, "SCENE", k->K[K_SCENELABEL] | 0xFF000000);
            ShDrawWrapped(s, Apxw.FontUi, c.left + 18, c.top + 28 + 14, tw, b->Scene, k->K[K_SCENETEXT] | 0xFF000000, 400);
        } else {
            CHAR name[100];
            strncpy(name, b->Character, sizeof(name) - 1);
            name[sizeof(name) - 1] = 0;
            for (PCHAR p = name; *p; p++) if (*p >= 'a' && *p <= 'z') *p -= 32;
            LONG cx = c.left + 16 + (c.right - c.left - 32 - 120) / 2 + 60;
            if (w->Hot < E_BEAT || (w->Hot - E_BEAT) / 8 != (int)i) cx = (c.left + c.right) / 2;
            FontDraw(s, Apxw.FontUiBold, cx - FontMeasure(Apxw.FontUiBold, name) / 2, c.top + 24, name, k->K[K_CHARNAME] | 0xFF000000);
            Centred(s, Apxw.FontUi, cx, c.top + 28 + 16, tw, b->Line, k->K[K_DIALOGUE] | 0xFF000000);
        }
        if (w->Hot >= E_BEAT && (w->Hot - E_BEAT) / 8 == (int)i) {
            for (int a = 1; a <= 4; a++) {
                RECT ar = ActionRect(c, a);
                BOOLEAN hot = w->Hot == E_BEAT + (int)i * 8 + a;
                BOOLEAN disabled = (a == 1 && i == 0) || (a == 2 && i + 1 == BeatCount);
                if (a == 4) { RedButton(s, ar, "", hot); for (int d = -4; d <= 4; d++) { GdiFillRect(s, MakeRect((ar.left + ar.right) / 2 + d, (ar.top + ar.bottom) / 2 + d, 2, 1), 0xFFFFFFFF); GdiFillRect(s, MakeRect((ar.left + ar.right) / 2 + d, (ar.top + ar.bottom) / 2 - d, 2, 1), 0xFFFFFFFF); } continue; }
                Button(s, ar, "", FALSE, hot && !disabled, FALSE);
                ULONG ink = disabled ? 0x60000000 | (k->K[K_MID] & 0xFFFFFF) : (a == 3 ? k->K[K_CHARNAME] : k->K[K_MID]) | 0xFF000000;
                LONG mx = (ar.left + ar.right) / 2, my = (ar.top + ar.bottom) / 2;
                if (a == 1) for (int t = 0; t < 5; t++) GdiFillRect(s, MakeRect(mx - t, my - 3 + t, 2 * t + 1, 1), ink);
                else if (a == 2) for (int t = 0; t < 5; t++) GdiFillRect(s, MakeRect(mx - t, my + 3 - t, 2 * t + 1, 1), ink);
                else { for (int t = -1; t <= 1; t++) GdiLine(s, mx - 6 + t, my + 6, mx + 5 + t, my - 5, ink); }
            }
        }
    }
    GdiSetClip(s, &clip);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    const SC_SKIN *k = S();
    LAYOUT L;
    Layout(c, &L);
    ULONG caret = (KeQueryTickCount() / 530) % 2 == 0;
    BOOLEAN active = ShIsActive(w);
    /* the window */
    Grad(s, c, 0, &k->G[SG_WINDOW]);
    if (k->Flags & F_LEATHER) for (LONG y = c.top; y < c.bottom; y += 2) GdiFillRect(s, MakeRect(c.left, y, c.right - c.left, 1), 0x06FFFFFF);
    Patterns(s, MakeRect(c.left, L.Header.bottom, c.right - c.left, c.bottom - L.Header.bottom));
    /* the menus */
    Grad(s, L.MenuBar, 0, &k->G[SG_MENU]);
    GdiFillRect(s, MakeRect(c.left, L.MenuBar.bottom - 1, c.right - c.left, 1), k->K[K_MENUBORDER]);
    for (int i = 0; i < 3; i++) {
        if (w->Hot == E_MENU + i) GdiFillRect(s, L.Menu[i], 0x30FFFFFF);
        FontDraw(s, Apxw.FontUi, L.Menu[i].left + 8, L.Menu[i].top + 16, MenuNames[i], k->K[K_MENUFG] | 0xFF000000);
    }
    /* the header */
    Grad(s, L.Header, 0, &k->G[SG_HEADER]);
    if (k->Flags & F_GLOSS) GdiRoundRect(s, MakeRect(L.Header.left, L.Header.top, L.Header.right - L.Header.left, k->HeaderH / 2), 0, k->K[K_HGLOSSTOP], k->K[K_HGLOSSBOT]);
    if (k->Flags & F_RIM) GdiFillRect(s, MakeRect(c.left, L.Header.bottom - 1, c.right - c.left, 1), k->K[K_HBORDER]);
    GdiFillRect(s, MakeRect(c.left, L.Header.bottom, c.right - c.left, 3), 0x22000000);
    LONG br = k->Radius[R_BTN];
    Grad(s, L.Logo, MIN(br, 16), &k->G[SG_LOGO]);
    Frame2(s, L.Logo, MIN(br, 16), k->K[K_LOGOTOP], k->K[K_LOGOBOT]);
    FontDraw(s, Apxw.FontUiBold, L.Logo.left + 14, L.Logo.top + 21, "SceneCraft", k->K[K_LOGOFG] | 0xFF000000);
    Grad(s, L.Title, k->Radius[R_TITLE], &k->G[SG_TITLEBOX]);
    Frame2(s, L.Title, k->Radius[R_TITLE], k->K[K_TITLETOP], k->K[K_TITLEBOT]);
    {
        RECT er = InflateRectR(L.Title, -6);
        LONG tw = FontMeasure(Apxw.FontUiBold, TitleEdit.Text);
        if (Focus != FOC_TITLE) FontDraw(s, Apxw.FontUiBold, (er.left + er.right - tw) / 2, er.top + 15, TitleEdit.Text[0] ? TitleEdit.Text : "Untitled Script", k->K[K_TITLEFG] | 0xFF000000);
        else ShEditPaintBare(s, er, &TitleEdit, active, caret);
    }
    Grad(s, L.Pill, k->Radius[R_PILL], &k->G[SG_PILL]);
    GdiRoundFrame(s, L.Pill, k->Radius[R_PILL], k->K[K_PILLBORDER]);
    CHAR bc[32];
    _snprintf(bc, sizeof(bc), "%u beat%s", BeatCount, BeatCount == 1 ? "" : "s");
    FontDraw(s, Apxw.FontUiBold, (L.Pill.left + L.Pill.right - FontMeasure(Apxw.FontUiBold, bc)) / 2, L.Pill.top + 18, bc, k->K[K_PILLFG] | 0xFF000000);

    /* the NEW BEAT panel */
    LONG pr = k->Radius[R_PANEL];
    Grad(s, L.Input, pr, &k->G[SG_PANEL]);
    Grad(s, InflateRectR(L.Input, -2), MAX(pr - 1, 0), &k->G[SG_PANELIN]);
    if (k->Flags & F_STRIPE) for (LONG y = L.Input.top + 4; y < L.Input.bottom - 4; y += 4) GdiFillRect(s, MakeRect(L.Input.left + 3, y, L.Input.right - L.Input.left - 6, 1), k->K[K_STRIPE]);
    Gloss(s, L.Input, pr, k->K[K_CGLOSSTOP] & 0x7FFFFFFF, 0);
    Frame2(s, L.Input, pr, k->K[K_PANELTOP], k->K[K_PANELBOT]);
    Glow(s, L.Input, pr);
    ULONG label = k->K[K_LABEL] | 0xFF000000;
    FontDraw(s, Apxw.FontSmall, L.Input.left + 16, L.Input.top + 28, EditingId ? "EDIT BEAT" : "NEW BEAT", label);
    Button(s, L.Dialogue, "Dialogue", CurType == T_DIALOGUE, w->Hot == E_DIALOGUE, w->Pressed == E_DIALOGUE);
    Button(s, L.SceneType, "Scene / Action", CurType == T_SCENE, w->Hot == E_SCENETYPE, w->Pressed == E_SCENETYPE);
    ULONG tbfg = k->K[K_TBFG] | 0xFF000000;
    if (CurType == T_DIALOGUE) {
        FontDraw(s, Apxw.FontSmall, L.Char.left, L.Char.top - 6, "CHARACTER", label);
        TextBoxBack(s, L.Char, Focus == FOC_CHAR);
        ShEditPaintBare(s, InflateRectR(L.Char, -4), &CharEdit, Focus == FOC_CHAR && active, caret);
        FontDraw(s, Apxw.FontSmall, L.Line.left, L.Line.top - 6, "LINE", label);
        TextBoxBack(s, L.Line, Focus == FOC_LINE);
        LineBox.Color = tbfg;
        OfcTextPaint(&LineBox, s, InflateRectR(L.Line, -6), Focus == FOC_LINE && active, caret);
    } else {
        FontDraw(s, Apxw.FontSmall, L.SceneBox.left, L.SceneBox.top - 6, "SCENE / ACTION", label);
        TextBoxBack(s, L.SceneBox, Focus == FOC_SCENE);
        SceneBox.Color = tbfg;
        OfcTextPaint(&SceneBox, s, InflateRectR(L.SceneBox, -6), Focus == FOC_SCENE && active, caret);
    }
    if ((LONG)(HintUntil - (ULONG)KeQueryTickCount()) > 0) RedButton(s, L.Add, "Fill in all fields", FALSE);
    else Button(s, L.Add, EditingId ? "Update Beat" : "+ Add Beat", TRUE, w->Hot == E_ADD, w->Pressed == E_ADD);
    if (EditingId) Button(s, L.Cancel, "Cancel Edit", FALSE, w->Hot == E_CANCEL, w->Pressed == E_CANCEL);
    LONG hy = (EditingId ? L.Cancel.bottom : L.Add.bottom) + 20;
    PCSTR hint = "Ctrl + Enter to add";
    FontDraw(s, Apxw.FontSmall, (L.Input.left + L.Input.right - FontMeasure(Apxw.FontSmall, hint)) / 2, hy, hint, k->K[K_HINT] | 0xFF000000);

    /* the script */
    PaintScript(w, s, L.Script);
}

/* ================================================================ hit testing */
static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    LAYOUT L;
    Layout(c, &L);
#define HIT(R, id) if (PtInRect(&L.R, x, y)) return id
    for (int i = 0; i < 3; i++) if (PtInRect(&L.Menu[i], x, y)) return E_MENU + i;
    HIT(Title, E_TITLE); HIT(Dialogue, E_DIALOGUE); HIT(SceneType, E_SCENETYPE); HIT(Add, E_ADD);
    if (EditingId) HIT(Cancel, E_CANCEL);
    if (CurType == T_DIALOGUE) { HIT(Char, E_CHAR); HIT(Line, E_LINE); }
    else HIT(SceneBox, E_SCENEBOX);
#undef HIT
    if (PtInRect(&L.Script, x, y)) {
        LONG yy = L.Script.top;
        for (ULONG i = 0; i < BeatCount; i++) {
            RECT cr = CardRect(L.Script, i, &yy);
            if (!PtInRect(&cr, x, y)) continue;
            for (int a = 1; a <= 4; a++) { RECT ar = ActionRect(cr, a); if (PtInRect(&ar, x, y)) return E_BEAT + (int)i * 8 + a; }
            return E_BEAT + (int)i * 8;
        }
        return E_SCRIPT;
    }
    return 0;
}

/* ================================================================ beats */
static PCHAR BoxText(OFC_TEXT *t) { return OfcStrDupN(t->Text ? t->Text : "", t->Len); }

static BOOLEAN Blank(PCSTR s) { for (; s && *s; s++) if (*s != ' ' && *s != '\n' && *s != '\r' && *s != '\t') return FALSE; return TRUE; }

static PCHAR Trimmed(PCSTR s)
{
    while (*s == ' ' || *s == '\n' || *s == '\r' || *s == '\t') s++;
    ULONG n = (ULONG)strlen(s);
    while (n && (s[n - 1] == ' ' || s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == '\t')) n--;
    return OfcStrDupN(s, n);
}

static VOID ClearForm(VOID) { ShEditSet(&CharEdit, "", FALSE); OfcTextSet(&LineBox, "", 0); OfcTextSet(&SceneBox, "", 0); }

static VOID SetType(int Type)
{
    CurType = Type;
    Focus = Type == T_DIALOGUE ? FOC_CHAR : FOC_SCENE;
    ShInvalidateWindow(&Win);
}

static VOID Commit(VOID)
{
    PCHAR line = BoxText(&LineBox), scene = BoxText(&SceneBox);
    BOOLEAN ok = CurType == T_DIALOGUE ? (!Blank(CharEdit.Text) && !Blank(line)) : !Blank(scene);
    if (!ok || (!EditingId && BeatCount >= MAX_BEATS)) {
        ExFreePool(line); ExFreePool(scene);
        HintUntil = (ULONG)KeQueryTickCount() + 1500;
        ShInvalidateWindow(&Win);
        return;
    }
    BEAT b = { EditingId ? EditingId : NextId++, CurType, Trimmed(CharEdit.Text), Trimmed(line), Trimmed(scene) };
    ExFreePool(line); ExFreePool(scene);
    if (EditingId) {
        for (ULONG i = 0; i < BeatCount; i++) if (Beats[i].Id == EditingId) { FreeBeat(&Beats[i]); Beats[i] = b; break; }
        EditingId = 0;
    } else Beats[BeatCount++] = b;
    ClearForm();
    Focus = CurType == T_DIALOGUE ? FOC_CHAR : FOC_SCENE;
    Changed();
    ShInvalidateWindow(&Win);
}

static VOID StartEdit(ULONG i)
{
    BEAT *b = &Beats[i];
    EditingId = b->Id;
    SetType(b->Type);
    ShEditSet(&CharEdit, b->Character, FALSE);
    OfcTextSet(&LineBox, b->Line, (ULONG)strlen(b->Line));
    OfcTextSet(&SceneBox, b->Scene, (ULONG)strlen(b->Scene));
    Focus = b->Type == T_DIALOGUE ? FOC_CHAR : FOC_SCENE;
}

static VOID Delete(ULONG i)
{
    if (Beats[i].Id == EditingId) { EditingId = 0; ClearForm(); }
    FreeBeat(&Beats[i]);
    memmove(&Beats[i], &Beats[i + 1], sizeof(BEAT) * (BeatCount - i - 1));
    memset(&Beats[--BeatCount], 0, sizeof(BEAT));
    Changed();
}

static VOID Move(ULONG i, int Dir)
{
    LONG j = (LONG)i + Dir;
    if (j < 0 || j >= (LONG)BeatCount) return;
    BEAT t = Beats[i];
    Beats[i] = Beats[j];
    Beats[j] = t;
    Changed();
}

/* ================================================================ files */
static VOID Docs(PWCHAR Out, ULONG Chars) { if (!LvDataFolder(L"SceneCraft", Out, Chars)) Out[0] = 0; }

static VOID Write(PCWSTR Path)
{
    OFC_BUF b = { 0 };
    OfcPuts(&b, "{\r\n  \"Title\": ");
    JsonEscape(&b, TitleEdit.Text);
    OfcPuts(&b, ",\r\n  \"Chunks\": [");
    for (ULONG i = 0; i < BeatCount; i++) {
        BEAT *t = &Beats[i];
        OfcPrintf(&b, "%s\r\n    {\r\n      \"Id\": %d,\r\n      \"Type\": %d,\r\n      \"Character\": ", i ? "," : "", t->Id, t->Type);
        JsonEscape(&b, t->Character);
        OfcPuts(&b, ",\r\n      \"Line\": ");
        JsonEscape(&b, t->Line);
        OfcPuts(&b, ",\r\n      \"Scene\": ");
        JsonEscape(&b, t->Scene);
        OfcPuts(&b, "\r\n    }");
    }
    OfcPuts(&b, BeatCount ? "\r\n  ]\r\n}" : "]\r\n}");
    if (!b.Failed && LvWriteFile(Path, &b)) { wcsncpy(CurrentFile, Path, ARRAYSIZE(CurrentFile) - 1); Modified = FALSE; SetTitle(); }
    else OfcMessage(&Win, "SceneCraft", "The script couldn't be saved.");
    OfcBufFree(&b);
}

static VOID SaveTo(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    WCHAR p[260];
    wcsncpy(p, Path, ARRAYSIZE(p) - 1);
    p[ARRAYSIZE(p) - 1] = 0;
    if (!OfcHasExt(p, L".scene") && wcslen(p) + 7 < ARRAYSIZE(p)) wcscat(p, L".scene");
    Write(p);
}

static VOID Save(VOID)
{
    if (CurrentFile[0]) { Write(CurrentFile); return; }
    WCHAR d[260], name[120];
    Docs(d, ARRAYSIZE(d));
    OfcToWide(name, ARRAYSIZE(name), TitleEdit.Text[0] ? TitleEdit.Text : "Untitled Script", (ULONG)strlen(TitleEdit.Text[0] ? TitleEdit.Text : "Untitled Script"));
    ShFileDialogEx(&Win, TRUE, "Save Script", d, name, L".scene", "SceneCraft scripts (.scene)", SaveTo, NULL);
}

static VOID OpenFile(PCWSTR Path)
{
    PCHAR d;
    ULONG n;
    if (!NT_SUCCESS(IoReadWholeFile(Path, (PVOID *)&d, &n))) { OfcMessage(&Win, "SceneCraft", "Could not open the file."); return; }
    JVAL *doc = JsonParse(d, n);
    ExFreePool(d);
    JVAL *chunks = JsonGet(doc, "Chunks");
    if (!chunks || chunks->Type != J_ARR) { JsonFree(doc); OfcMessage(&Win, "SceneCraft", "Could not open the file: it isn't a SceneCraft script."); return; }
    ClearScript();
    EditingId = 0;
    ClearForm();
    ShEditSet(&TitleEdit, JsonStr(JsonGet(doc, "Title")), FALSE);
    for (ULONG i = 0; i < chunks->Count && BeatCount < MAX_BEATS; i++) {
        JVAL *c = chunks->Items[i], *type = JsonGet(c, "Type"), *id = JsonGet(c, "Id");
        BEAT *b = &Beats[BeatCount++];
        b->Id = id && id->Type == J_NUM ? id->Num : (LONG)BeatCount;
        b->Type = type && type->Type == J_NUM ? (type->Num == 1 ? T_SCENE : T_DIALOGUE) : !_stricmp(JsonStr(type), "Scene") ? T_SCENE : T_DIALOGUE;
        b->Character = OfcStrDup(JsonStr(JsonGet(c, "Character")));
        b->Line = OfcStrDup(JsonStr(JsonGet(c, "Line")));
        b->Scene = OfcStrDup(JsonStr(JsonGet(c, "Scene")));
        if (b->Id >= NextId) NextId = b->Id + 1;
    }
    JsonFree(doc);
    wcsncpy(CurrentFile, Path, ARRAYSIZE(CurrentFile) - 1);
    Modified = FALSE;
    Scroll = 0;
    SetTitle();
    ShInvalidateWindow(&Win);
}

static VOID OpenFrom(PVOID Ctx, PCWSTR Path) { UNREFERENCED_PARAMETER(Ctx); if (Path) OpenFile(Path); }

static VOID Upper(OFC_BUF *b, PCSTR s) { for (; *s; s++) { CHAR c = *s >= 'a' && *s <= 'z' ? *s - 32 : *s; OfcPut(b, &c, 1); } }

static VOID ExportTo(PVOID Ctx, PCWSTR Path)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (!Path) return;
    OFC_BUF b = { 0 };
    PCSTR title = TitleEdit.Text[0] ? TitleEdit.Text : "Untitled Script";
    Upper(&b, title);
    OfcPuts(&b, "\r\n");
    for (ULONG i = 0; i < strlen(title); i++) OfcPuts(&b, "=");
    OfcPuts(&b, "\r\n\r\n");
    for (ULONG i = 0; i < BeatCount; i++) {
        BEAT *t = &Beats[i];
        if (t->Type == T_SCENE) { OfcPuts(&b, "\r\n"); Upper(&b, t->Scene); OfcPuts(&b, "\r\n\r\n"); }
        else { OfcPuts(&b, "\r\n                    "); Upper(&b, t->Character); OfcPrintf(&b, "\r\n          %s\r\n", t->Line); }
    }
    static PCSTR const ok[] = { "OK" };
    if (!b.Failed && LvWriteFile(Path, &b)) ShMessageBox(&Win, "Done", "Script exported!", MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
    else OfcMessage(&Win, "SceneCraft", "The script couldn't be exported.");
    OfcBufFree(&b);
}

static VOID NewNow(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button != 0) return;
    ClearScript();
    EditingId = 0;
    CurrentFile[0] = 0;
    ShEditSet(&TitleEdit, "Untitled Script", FALSE);
    ClearForm();
    Modified = FALSE;
    Scroll = 0;
    SetTitle();
    ShInvalidateWindow(&Win);
}

static VOID New(VOID)
{
    if (!BeatCount) { NewNow(NULL, 0); return; }
    static PCSTR const yn[] = { "Yes", "No" };
    ShMessageBox(&Win, "New Script", "Start a new script? Unsaved changes will be lost.", MB_ICON_QUESTION, yn, 2, 1, 1, NewNow, NULL);
}

/* ================================================================ skins */
static SHWINDOW SkinWin;
static LONG SkinScroll;
static VOID ApplySkin(ULONG i) { SkinIx = i; LvSet(&Ini, "Skin", ScSkins[i].Name); LvSettingsSave(&Ini); ShInvalidateWindow(&Win); ShInvalidateWindow(&SkinWin); }

static RECT SkTile(RECT c, ULONG i)
{
    LONG cols = MAX(1, (c.right - c.left - 16) / 190);
    return MakeRect(c.left + 10 + (LONG)(i % (ULONG)cols) * 190, c.top + 44 + (LONG)(i / (ULONG)cols) * 74 - SkinScroll, 182, 68);
}

static VOID SkPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiFillRect(s, c, 0xFFF4F5F7);
    RECT clip = s->Clip, area = MakeRect(c.left, c.top + 40, c.right - c.left, c.bottom - c.top - 40), cl;
    if (IntersectRect(&cl, &clip, &area)) {
        GdiSetClip(s, &cl);
        for (ULONG i = 0; i < ScSkinCount; i++) {
            RECT t = SkTile(c, i);
            if (t.bottom < area.top || t.top > area.bottom) continue;
            const SC_SKIN *k = &ScSkins[i];
            BOOLEAN cur = i == SkinIx, hot = w->Hot == 100 + (int)i;
            if (cur || hot) GdiRoundRect(s, t, 4, cur ? 0xFFCCE4F7 : 0xFFE5F1FB, cur ? 0xFFCCE4F7 : 0xFFE5F1FB);
            if (cur) GdiRoundFrame(s, t, 4, 0xFF3C7FB1);
            /* a little picture: the window, its header, a panel and the Add button */
            RECT p = MakeRect(t.left + 6, t.top + 6, 72, 56);
            Grad(s, p, 3, &k->G[SG_WINDOW]);
            Grad(s, MakeRect(p.left, p.top, 72, 12), 0, &k->G[SG_HEADER]);
            Grad(s, MakeRect(p.left + 4, p.top + 16, 26, 36), 3, &k->G[SG_PANEL]);
            Grad(s, MakeRect(p.left + 7, p.top + 42, 20, 7), 2, &k->G[SG_PRIMARY]);
            if (k->Symbol >= 0) GdiRoundRect(s, MakeRect(p.left + 34, p.top + 16, 34, 36), 3, 0xFF000000, 0xFF000000);
            else Grad(s, MakeRect(p.left + 34, p.top + 16, 34, 36), 3, &k->G[SG_DIALOGUE]);
            GdiRoundFrame(s, p, 3, 0x60000000);
            ShDrawWrapped(s, Apxw.FontSmall, t.left + 86, t.top + 22, t.right - t.left - 90, k->Name, 0xFF1E242E, 3);
        }
        GdiSetClip(s, &clip);
    }
    GdiFillRect(s, MakeRect(c.left, c.top, c.right - c.left, 40), 0xFFFFFFFF);
    CHAR h[120];
    _snprintf(h, sizeof(h), "%u skins. Wearing: %s.", ScSkinCount, S()->Name);
    FontDraw(s, Apxw.FontUi, c.left + 12, c.top + 25, h, 0xFF1E242E);
    GdiFillRect(s, MakeRect(c.left, c.top + 39, c.right - c.left, 1), 0xFFD0D4DA);
}

static int SkHit(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (y < c.top + 40) return 0;
    for (ULONG i = 0; i < ScSkinCount; i++) { RECT t = SkTile(c, i); if (PtInRect(&t, x, y)) return 100 + (int)i; }
    return 0;
}
static VOID SkClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl) { UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl); if (id >= 100 && id < 100 + (int)ScSkinCount) ApplySkin((ULONG)(id - 100)); }
static VOID SkWheel(PSHWINDOW w, LONG Delta)
{
    RECT c = ShClientRect(w);
    LONG cols = MAX(1, (c.right - c.left - 16) / 190), rows = ((LONG)ScSkinCount + cols - 1) / cols;
    SkinScroll = CLAMP(SkinScroll - Delta, 0, MAX(0, rows * 74 + 60 - (c.bottom - c.top)));
    ShInvalidateWindow(w);
}
static VOID SkKey(PSHWINDOW w, PKEY_EVENT k) { if (!k->Up && k->Code == 0x01) ShCloseWindow(w); }

static VOID ChooseSkin(VOID)
{
    if (!SkinWin.Paint) {
        SkinWin.Title = "Choose Skin";
        SkinWin.Icon = Win.Icon;
        SkinWin.MinW = 420;
        SkinWin.MinH = 300;
        SkinWin.Paint = SkPaint;
        SkinWin.HitTest = SkHit;
        SkinWin.Click = SkClick;
        SkinWin.Wheel = SkWheel;
        SkinWin.Key = SkKey;
        SkinWin.NoDarkFilter = TRUE;
        ShRegisterWindow(&SkinWin);
        SkinWin.Rect = MakeRect(Win.Rect.left + 60, Win.Rect.top + 40, 4 * 190 + 26 + 2 * FRAME, 560);
    }
    ShOpenWindow(&SkinWin);
    ShBringToFront(&SkinWin);
}

/* ================================================================ menus and input */
enum { C_NEW = 100, C_OPEN, C_SAVE, C_SAVEAS, C_EXPORT, C_EXIT, C_CUT = 120, C_COPY, C_PASTE, C_SELALL, C_SKIN = 140, C_ABOUT };

static VOID ShowMenu(int Which, RECT At)
{
    static SH_MENU_ITEM m[8];
    ULONG n = 0;
#define ITEM(t, c) (m[n++] = (SH_MENU_ITEM){ t, c, FALSE, FALSE, NULL, 0, FALSE, FALSE })
#define SEP() (m[n++] = (SH_MENU_ITEM){ NULL, 0 })
    if (Which == 0) { ITEM("New Script\tCtrl+N", C_NEW); ITEM("Open Script...\tCtrl+O", C_OPEN); ITEM("Save Script\tCtrl+S", C_SAVE); ITEM("Save Script As...", C_SAVEAS);
                      SEP(); ITEM("Export as Text...\tCtrl+Shift+E", C_EXPORT); SEP(); ITEM("Exit", C_EXIT); }
    else if (Which == 1) { ITEM("Cut\tCtrl+X", C_CUT); ITEM("Copy\tCtrl+C", C_COPY); ITEM("Paste\tCtrl+V", C_PASTE); SEP(); ITEM("Select All\tCtrl+A", C_SELALL); }
    else { ITEM("Choose Skin...", C_SKIN); SEP(); ITEM("About SceneCraft...", C_ABOUT); }
#undef ITEM
#undef SEP
    ShShowPopupMenu(&Win, m, n, At.left, At.bottom);
}

static OFC_TEXT *FocusBox(VOID) { return Focus == FOC_LINE ? &LineBox : Focus == FOC_SCENE ? &SceneBox : NULL; }
static SH_EDIT *FocusEdit(VOID) { return Focus == FOC_TITLE ? &TitleEdit : Focus == FOC_CHAR ? &CharEdit : NULL; }

static VOID Key(PSHWINDOW w, PKEY_EVENT k);
static VOID SendKey(USHORT Code, CHAR Ch) { KEY_EVENT k; memset(&k, 0, sizeof(k)); k.Code = Code; k.Ch = Ch; k.Ctrl = TRUE; Key(&Win, &k); }

static VOID MenuCommand(PSHWINDOW w, int c)
{
    WCHAR d[260];
    switch (c) {
    case C_NEW: New(); break;
    case C_OPEN: Docs(d, ARRAYSIZE(d)); ShFileDialogEx(w, FALSE, "Open Script", d, NULL, L".scene", "SceneCraft scripts (.scene)", OpenFrom, NULL); break;
    case C_SAVE: Save(); break;
    case C_SAVEAS: { WCHAR name[120]; Docs(d, ARRAYSIZE(d)); OfcToWide(name, ARRAYSIZE(name), TitleEdit.Text, (ULONG)strlen(TitleEdit.Text)); ShFileDialogEx(w, TRUE, "Save Script", d, name, L".scene", "SceneCraft scripts (.scene)", SaveTo, NULL); break; }
    case C_EXPORT: { WCHAR name[120]; Docs(d, ARRAYSIZE(d)); OfcToWide(name, ARRAYSIZE(name), TitleEdit.Text, (ULONG)strlen(TitleEdit.Text)); ShFileDialogEx(w, TRUE, "Export as Text", d, name, L".txt", "Text files (.txt)", ExportTo, NULL); break; }
    case C_EXIT: ShRequestClose(w); break;
    case C_CUT: SendKey(0x2D, 0); break;
    case C_COPY: SendKey(0x2E, 0); break;
    case C_PASTE: SendKey(0x2F, 0); break;
    case C_SELALL: SendKey(0x1E, 0); break;
    case C_SKIN: ChooseSkin(); break;
    case C_ABOUT: {
        static PCSTR const ok[] = { "OK" };
        ShMessageBox(w, "About SceneCraft", "SceneCraft\nVersion 1.0 for Apex Live\n\nA screenwriting program: dialogue and scene beats, laid out as a screenplay. "
                     "79 skins, the Apex Guard among them.\n\nMade by Apex Studios; ported from the Windows version.", MB_ICON_INFO, ok, 1, 0, 0, NULL, NULL);
        break;
    }
    }
    ShInvalidateWindow(w);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    LAYOUT L;
    Layout(ShClientRect(w), &L);
    if (Focus == FOC_TITLE && id != E_TITLE) { if (!TitleEdit.Text[0]) ShEditSet(&TitleEdit, "Untitled Script", FALSE); Changed(); }
    if (id >= E_MENU && id < E_MENU + 3) ShowMenu(id - E_MENU, L.Menu[id - E_MENU]);
    else if (id == E_TITLE) { Focus = FOC_TITLE; ShEditClick(&TitleEdit, InflateRectR(L.Title, -6), x); }
    else if (id == E_DIALOGUE) SetType(T_DIALOGUE);
    else if (id == E_SCENETYPE) SetType(T_SCENE);
    else if (id == E_CHAR) { Focus = FOC_CHAR; ShEditClick(&CharEdit, InflateRectR(L.Char, -4), x); }
    else if (id == E_LINE) { Focus = FOC_LINE; OfcTextClick(&LineBox, InflateRectR(L.Line, -6), x, y, FALSE, Dbl); }
    else if (id == E_SCENEBOX) { Focus = FOC_SCENE; OfcTextClick(&SceneBox, InflateRectR(L.SceneBox, -6), x, y, FALSE, Dbl); }
    else if (id == E_ADD) Commit();
    else if (id == E_CANCEL) { EditingId = 0; ClearForm(); }
    else if (id >= E_BEAT) {
        ULONG i = (ULONG)(id - E_BEAT) / 8;
        int a = (id - E_BEAT) % 8;
        if (i < BeatCount) {
            if (a == 1) Move(i, -1);
            else if (a == 2) Move(i, 1);
            else if (a == 3 || (a == 0 && Dbl)) StartEdit(i);
            else if (a == 4) Delete(i);
        }
    }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE p)
{
    UNREFERENCED_PARAMETER(p);
    LAYOUT L;
    Layout(ShClientRect(w), &L);
    if (id == E_LINE) OfcTextDrag(&LineBox, InflateRectR(L.Line, -6), x, y);
    else if (id == E_SCENEBOX) OfcTextDrag(&SceneBox, InflateRectR(L.SceneBox, -6), x, y);
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Ctrl && !k->Alt) {
        if (k->Code == 0x1C || k->Ch == '\n') { Commit(); return; }                  /* Ctrl+Enter */
        if (k->Code == 0x31) { New(); return; }
        if (k->Code == 0x18) { MenuCommand(w, C_OPEN); return; }
        if (k->Code == 0x1F) { Save(); return; }
        if (k->Code == 0x12 && k->Shift) { MenuCommand(w, C_EXPORT); return; }
    }
    if (k->Code == 0x0F) {                                                           /* Tab */
        if (CurType == T_DIALOGUE) Focus = Focus == FOC_CHAR ? FOC_LINE : FOC_CHAR;
        else Focus = FOC_SCENE;
        ShInvalidateWindow(w);
        return;
    }
    if (k->Code == 0x01 && EditingId) { EditingId = 0; ClearForm(); ShInvalidateWindow(w); return; }
    SH_EDIT *e = FocusEdit();
    OFC_TEXT *t = FocusBox();
    if (e) {
        if (k->Ch == '\n') { if (Focus == FOC_TITLE) { Focus = CurType == T_DIALOGUE ? FOC_CHAR : FOC_SCENE; Changed(); } else Focus = FOC_LINE; ShInvalidateWindow(w); return; }
        if (ShEditKey(e, k)) { if (Focus == FOC_TITLE) Changed(); ShInvalidateWindow(w); }
    } else if (t && OfcTextKey(t, k)) ShInvalidateWindow(w);
}

static VOID Wheel(PSHWINDOW w, LONG Delta)
{
    LAYOUT L;
    Layout(ShClientRect(w), &L);
    LONG y = L.Script.top, total;
    LONG save = Scroll;
    Scroll = 0;
    for (ULONG i = 0; i < BeatCount; i++) CardRect(L.Script, i, &y);
    Scroll = save;
    total = y - L.Script.top + 32;
    Scroll = CLAMP(Scroll - Delta, 0, MAX(0, total - (L.Script.bottom - L.Script.top)));
    ShInvalidateWindow(w);
}

static VOID Tick(PSHWINDOW w)
{
    static ULONG last;
    ULONG t = (ULONG)KeQueryTickCount() / 530;
    if (t != last) { last = t; ShInvalidateWindow(w); }
}

static VOID AskSaveDone(int Choice)
{
    if (Choice == 0) { Save(); if (!Modified) ShCloseWindow(&Win); }
    else if (Choice == 1) { Modified = FALSE; ShCloseWindow(&Win); }
}

static BOOLEAN QueryClose(PSHWINDOW w)
{
    if (!Modified || !BeatCount) return TRUE;
    OfcAskSave(w, "SceneCraft", TitleEdit.Text[0] ? TitleEdit.Text : "Untitled Script", AskSaveDone);
    return FALSE;
}

/* ================================================================ the program */
NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        Icon = LvIcon(Args, L"SCENE.AIM");
        IconSmall = LvIcon(Args, L"SCENE16.AIM");
        LvSettingsLoad(&Ini, L"scenecraft.ini");
        PCSTR skin = LvGet(&Ini, "Skin", "Frutiger Aero");
        for (ULONG i = 0; i < ScSkinCount; i++) if (!_stricmp(ScSkins[i].Name, skin)) SkinIx = i;
        OfcTextInit(&LineBox, Apxw.FontUi);
        OfcTextInit(&SceneBox, Apxw.FontUi);
        ShEditSet(&TitleEdit, "Untitled Script", FALSE);
        Win.Icon = IconSmall ? IconSmall : ShIcons.Doc16;
        RECT wa = ShWorkArea();
        LONG ww = MIN(1000, wa.right - wa.left - 40), wh = MIN(680, wa.bottom - wa.top - 30);
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - ww) / 2, wa.top + (wa.bottom - wa.top - wh) / 2, ww, wh);
        Win.MinW = 760;
        Win.MinH = 520;
        Win.NoDarkFilter = TRUE;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Drag = Drag;
        Win.Key = Key;
        Win.Wheel = Wheel;
        Win.Tick = Tick;
        Win.MenuCommand = MenuCommand;
        Win.QueryClose = QueryClose;
        SetTitle();
        ShRegisterWindow(&Win);
    }
    if (Args->Document && OfcHasExt(Args->Document, L".scene")) OpenFile(Args->Document);
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
