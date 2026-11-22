/*
 * lv.c - the Apex Live programs' shared pieces (see lv.h).
 */
#include "lv.h"

/* ------------------------------------------------------------ the mark and the header */
VOID LvRing(PSURFACE s, LONG cx, LONG cy, LONG r)
{
    static const ULONG cols[4] = { RGB(40, 140, 240), RGB(60, 190, 90), RGB(250, 180, 40), RGB(235, 70, 70) };
    LONG w = MAX(2, r / 3);
    for (LONG y = -r; y <= r; y++)
        for (LONG x = -r; x <= r; x++) {
            LONG d2 = x * x + y * y;
            if (d2 > r * r || d2 < (r - w) * (r - w)) continue;
            /* the quarter by angle: right-bottom, bottom-left, left-top, top-right, with small gaps */
            int q = x >= 0 ? (y >= 0 ? 0 : 3) : (y >= 0 ? 1 : 2);
            LONG ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
            if (ax < w / 2 + 1 || ay < w / 2 + 1) continue;                  /* the gaps at the axes */
            GdiFillRect(s, MakeRect(cx + x, cy + y, 1, 1), cols[q]);
        }
    LONG k = r * 2 / 5;
    for (LONG i = -k; i <= k; i++) {                                         /* the spark: a four-pointed star */
        LONG half = (k - (i < 0 ? -i : i)) / 3;
        GdiFillRect(s, MakeRect(cx - half, cy + i, half * 2 + 1, 1), RGB(255, 255, 255));
        GdiFillRect(s, MakeRect(cx + i, cy - half, 1, half * 2 + 1), RGB(255, 255, 255));
    }
}

VOID LvHeader(PSURFACE s, RECT r, PAPXIMAGE Icon, PCSTR Title, PCSTR Sub)
{
    GdiGradientRect(s, r, RGB(44, 58, 82), RGB(22, 30, 46));
    GdiSoftGlow(s, r.right - 120, r.top + 10, 140, ARGB(60, 80, 160, 255));
    GdiFillRect(s, MakeRect(r.left, r.bottom - 3, r.right - r.left, 3), LV_ACCENT);
    LONG x = r.left + 20, cy = (r.top + r.bottom - 3) / 2;
    if (Icon) { GdiDrawImageScaled(s, Icon, MakeRect(x, cy - 22, 44, 44), 255); x += 58; }
    else { LvRing(s, x + 20, cy, 18); x += 52; }
    FontDraw(s, Apxw.FontDisplay, x, cy + 10, Title, RGB(255, 255, 255));
    if (Sub) FontDraw(s, Apxw.FontUi, x + FontMeasure(Apxw.FontDisplay, Title) + 14, cy + 8, Sub, RGB(170, 190, 220));
}

VOID LvProgress(PSURFACE s, RECT r, ULONG Done, ULONG Total)
{
    GdiRoundRect(s, r, 3, RGB(230, 230, 230), RGB(248, 248, 248));
    GdiRoundFrame(s, r, 3, RGB(170, 175, 182));
    LONG fw = (LONG)((ULONGLONG)(r.right - r.left - 2) * MIN(Done, Total) / MAX(Total, 1u));
    if (fw > 0) GdiRoundRect(s, MakeRect(r.left + 1, r.top + 1, fw, r.bottom - r.top - 2), 2, RGB(90, 180, 250), LV_ACCENT);
}

/* ------------------------------------------------------------ stars */
static VOID Star(PSURFACE s, LONG cx, LONG cy, BOOLEAN On, BOOLEAN Hot)
{
    /* a five-pointed star, scanline by scanline from its outline */
    static const signed char px[10] = { 0, 2, 7, 3, 4, 0, -4, -3, -7, -2 }, py[10] = { -7, -2, -2, 1, 7, 4, 7, 1, -2, -2 };
    ULONG fill = Hot ? RGB(255, 190, 60) : On ? RGB(250, 170, 20) : RGB(214, 218, 226);
    for (LONG y = -7; y <= 7; y++) {
        LONG xs[10], n = 0;
        for (int i = 0; i < 10; i++) {
            int j = (i + 1) % 10;
            LONG y0 = py[i], y1 = py[j];
            if ((y0 <= y && y1 > y) || (y1 <= y && y0 > y)) xs[n++] = px[i] + (y - y0) * (px[j] - px[i]) / (y1 - y0);
        }
        for (LONG a = 0; a < n; a++) for (LONG b = a + 1; b < n; b++) if (xs[b] < xs[a]) { LONG t = xs[a]; xs[a] = xs[b]; xs[b] = t; }
        for (LONG a = 0; a + 1 < n; a += 2) GdiFillRect(s, MakeRect(cx + xs[a], cy + y, xs[a + 1] - xs[a] + 1, 1), fill);
    }
}
VOID LvStars(PSURFACE s, LONG X, LONG Y, int Rating, int Hot)
{
    for (int i = 0; i < 5; i++) Star(s, X + 8 + i * 16, Y + 8, i < Rating, Hot >= 0 && i <= Hot);
}
int LvStarAt(LONG X, LONG Y, LONG Px, LONG Py)
{
    if (Py < Y || Py >= Y + 16 || Px < X || Px >= X + 80) return 0;
    return (int)((Px - X) / 16) + 1;
}

/* ------------------------------------------------------------ scroll bars and sliders */
LONG LvClamp(LONG v, LONG lo, LONG hi) { return v < lo ? lo : v > hi ? hi : v; }

RECT LvScrollPaint(PSURFACE s, RECT Bar, LONG Pos, LONG Page, LONG Total, BOOLEAN Hot)
{
    GdiFillRect(s, Bar, RGB(240, 240, 242));
    LONG h = Bar.bottom - Bar.top;
    if (Total <= Page || h < 20) return MakeRect(0, 0, 0, 0);
    LONG th = MAX(24, (LONG)((LONGLONG)h * Page / Total)), ty = Bar.top + (LONG)((LONGLONG)(h - th) * Pos / MAX(1, Total - Page));
    RECT t = MakeRect(Bar.left + 2, ty, Bar.right - Bar.left - 4, th);
    GdiRoundRect(s, t, 4, Hot ? RGB(150, 154, 162) : RGB(190, 194, 200), Hot ? RGB(150, 154, 162) : RGB(190, 194, 200));
    return t;
}

LONG LvScrollDrag(RECT Bar, LONG Page, LONG Total, LONG Grab, LONG Y)
{
    LONG h = Bar.bottom - Bar.top;
    if (Total <= Page) return 0;
    LONG th = MAX(24, (LONG)((LONGLONG)h * Page / Total));
    LONG ty = LvClamp(Y - Grab - Bar.top, 0, h - th);
    return (LONG)((LONGLONG)ty * (Total - Page) / MAX(1, h - th));
}

VOID LvSlider(PSURFACE s, RECT r, LONG Value, LONG Min, LONG Max, BOOLEAN Hot, ULONG Fill)
{
    LONG cy = (r.top + r.bottom) / 2, w = r.right - r.left - 12;
    LONG x = r.left + 6 + (LONG)((LONGLONG)w * (LvClamp(Value, Min, Max) - Min) / MAX(1, Max - Min));
    GdiRoundRect(s, MakeRect(r.left + 6, cy - 2, w, 4), 2, RGB(200, 204, 210), RGB(200, 204, 210));
    LONG zero = Min < 0 && Max > 0 ? r.left + 6 + (LONG)((LONGLONG)w * -Min / (Max - Min)) : r.left + 6;
    GdiFillRect(s, MakeRect(MIN(zero, x), cy - 2, x > zero ? x - zero : zero - x, 4), Fill);
    GdiRoundRect(s, MakeRect(x - 6, cy - 7, 12, 14), 6, Hot ? RGB(255, 255, 255) : RGB(250, 250, 252), RGB(226, 230, 236));
    GdiRoundFrame(s, MakeRect(x - 6, cy - 7, 12, 14), 6, Hot ? LV_ACCENT : RGB(130, 138, 150));
}

LONG LvSliderValue(RECT r, LONG Min, LONG Max, LONG X)
{
    LONG w = r.right - r.left - 12;
    return Min + (LONG)((LONGLONG)(LvClamp(X - r.left - 6, 0, w)) * (Max - Min) / MAX(1, w));
}

/* ------------------------------------------------------------ tabs */
RECT LvTabRect(RECT r, PCSTR const *Names, int Count, int i)
{
    LONG x = r.left + 8;
    for (int k = 0; k < i && k < Count; k++) x += FontMeasure(Apxw.FontUi, Names[k]) + 28;
    return MakeRect(x, r.top, FontMeasure(Apxw.FontUi, Names[i]) + 24, r.bottom - r.top);
}
VOID LvTabs(PSURFACE s, RECT r, PCSTR const *Names, int Count, int Current, int Hot)
{
    GdiFillRect(s, MakeRect(r.left, r.bottom - 1, r.right - r.left, 1), RGB(204, 210, 220));
    for (int i = 0; i < Count; i++) {
        RECT t = LvTabRect(r, Names, Count, i);
        if (i == Current) {
            GdiRoundRect(s, MakeRect(t.left, t.top + 2, t.right - t.left, t.bottom - t.top), 4, RGB(255, 255, 255), RGB(255, 255, 255));
            GdiRoundFrame(s, MakeRect(t.left, t.top + 2, t.right - t.left, t.bottom - t.top + 4), 4, RGB(204, 210, 220));
            GdiFillRect(s, MakeRect(t.left + 1, t.bottom - 1, t.right - t.left - 2, 1), RGB(255, 255, 255));
            GdiFillRect(s, MakeRect(t.left + 4, t.top + 2, t.right - t.left - 8, 2), LV_ACCENT);
        } else if (i == Hot) GdiRoundRect(s, MakeRect(t.left + 1, t.top + 4, t.right - t.left - 2, t.bottom - t.top - 5), 4, RGB(232, 240, 250), RGB(232, 240, 250));
        FontDraw(s, i == Current ? Apxw.FontUiBold : Apxw.FontUi, t.left + 12, (t.top + t.bottom) / 2 + 6, Names[i],
                 i == Current ? RGB(20, 30, 44) : RGB(70, 80, 96));
    }
}
int LvTabAt(RECT r, PCSTR const *Names, int Count, LONG x, LONG y)
{
    for (int i = 0; i < Count; i++) { RECT t = LvTabRect(r, Names, Count, i); if (PtInRect(&t, x, y)) return i; }
    return -1;
}

/* ------------------------------------------------------------ icons */
PAPXIMAGE LvIcon(PAPEX_PROGRAM_ARGS Args, PCWSTR Name)
{
    WCHAR p[260], rel[80];
    ShJoinPath(p, ARRAYSIZE(p), Args->Folder, Name);
    PAPXIMAGE i = ShLoadImageFile(p);
    if (i) return i;
    _snwprintf(rel, ARRAYSIZE(rel), L"ICONS\\%s", Name);
    ShJoinPath(p, ARRAYSIZE(p), Args->Folder, rel);
    if ((i = ShLoadImageFile(p))) return i;
    _snwprintf(rel, ARRAYSIZE(rel), L"..\\ICONS\\%s", Name);                /* run from the disc's LIVE folder */
    ShJoinPath(p, ARRAYSIZE(p), Args->Folder, rel);
    return ShLoadImageFile(p);
}

/* ------------------------------------------------------------ settings */
BOOLEAN LvDataFolder(PCWSTR Sub, PWCHAR Out, ULONG Chars)
{
    WCHAR base[260];
    if (!OfcDataFolder(L"Apex Live", base, ARRAYSIZE(base))) return FALSE;
    if (!Sub || !*Sub) { wcsncpy(Out, base, Chars - 1); Out[Chars - 1] = 0; return TRUE; }
    ShJoinPath(Out, Chars, base, Sub);
    return OfcMakeFolder(Out);
}

VOID LvSettingsLoad(LV_SETTINGS *S, PCWSTR File)
{
    S->Count = 0;
    WCHAR d[260];
    if (!LvDataFolder(NULL, d, ARRAYSIZE(d))) { S->Path[0] = 0; return; }
    ShJoinPath(S->Path, ARRAYSIZE(S->Path), d, File);
    OFC_LINES L;
    if (!OfcLinesOpen(&L, S->Path)) return;
    PCHAR line;
    while ((line = OfcNextLine(&L)) && S->Count < ARRAYSIZE(S->Items)) {
        PCHAR eq = strchr(line, '=');
        if (!eq || line[0] == ';') continue;
        *eq = 0;
        strncpy(S->Items[S->Count].Key, line, sizeof(S->Items[0].Key) - 1);
        strncpy(S->Items[S->Count].Value, eq + 1, sizeof(S->Items[0].Value) - 1);
        S->Count++;
    }
    OfcLinesClose(&L);
}

VOID LvSettingsSave(LV_SETTINGS *S)
{
    if (!S->Path[0]) return;
    OFC_BUF b = { 0 };
    for (ULONG i = 0; i < S->Count; i++) OfcPrintf(&b, "%s=%s\r\n", S->Items[i].Key, S->Items[i].Value);
    LvWriteFile(S->Path, &b);
    OfcBufFree(&b);
}

PCSTR LvGet(LV_SETTINGS *S, PCSTR Key, PCSTR Default)
{
    for (ULONG i = 0; i < S->Count; i++) if (!_stricmp(S->Items[i].Key, Key)) return S->Items[i].Value;
    return Default;
}
LONG LvGetInt(LV_SETTINGS *S, PCSTR Key, LONG Default)
{
    PCSTR v = LvGet(S, Key, NULL);
    if (!v || !*v) return Default;
    LONG n = 0, sign = 1;
    if (*v == '-') { sign = -1; v++; }
    while (*v >= '0' && *v <= '9') n = n * 10 + (*v++ - '0');
    return n * sign;
}
VOID LvSet(LV_SETTINGS *S, PCSTR Key, PCSTR Value)
{
    ULONG i = 0;
    while (i < S->Count && _stricmp(S->Items[i].Key, Key)) i++;
    if (i == S->Count) { if (i == ARRAYSIZE(S->Items)) return; strncpy(S->Items[i].Key, Key, sizeof(S->Items[0].Key) - 1); S->Count++; }
    strncpy(S->Items[i].Value, Value, sizeof(S->Items[0].Value) - 1);
    S->Items[i].Value[sizeof(S->Items[0].Value) - 1] = 0;
}
VOID LvSetInt(LV_SETTINGS *S, PCSTR Key, LONG Value) { CHAR b[16]; _snprintf(b, sizeof(b), "%ld", Value); LvSet(S, Key, b); }

BOOLEAN LvWriteFile(PCWSTR Path, OFC_BUF *B)
{
    if (B->Failed) return FALSE;
    return NT_SUCCESS(IoWriteWholeFile(Path, B->Data ? B->Data : "", B->Len));
}
