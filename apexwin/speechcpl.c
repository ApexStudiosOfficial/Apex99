/*
 * speechcpl.c - Control Panel > Speech (Milestone 38), like Windows' Speech Properties "Text to Speech" tab:
 * which voice programs speak with when they don't choose one (SAPI's default voice, and Narrator's),
 * how fast it talks, and a "Preview voice" button. Saved by the speech service (narrator.c, SPEECH.INI).
 */
#include "shell.h"

SHWINDOW SpeechWindow;

enum { SP_VOICE = EL_FIRST, SP_RATE = EL_FIRST + 16, SP_PREVIEW, SP_OK, SP_CANCEL, SP_APPLY };

static ULONG Voice, OldVoice;
static LONG Rate, OldRate;
static ULONG PreviewOwner;

#define MAX_SHOWN 8
static ULONG Shown(VOID) { ULONG n = SpkVoiceCount(); return n < MAX_SHOWN ? n : MAX_SHOWN; }
static RECT VoiceRect(RECT c, ULONG i) { return MakeRect(c.left + 20, c.top + 74 + (LONG)i * 28, c.right - c.left - 40, 26); }
/* below the list (room for seven voices: ApexOS's four and Microsoft's three) */
static LONG ListBottom(RECT c) { return c.top + 74 + 7 * 28; }
static RECT RateRect(RECT c) { return MakeRect(c.left + 60, ListBottom(c) + 50, c.right - c.left - 120, 22); }
static RECT PreviewRect(RECT c) { return MakeRect(c.right - 140, ListBottom(c) + 8, 120, 26); }
static RECT BtnRect(RECT c, int i) { return MakeRect(c.right - 12 - (3 - i) * 88, c.bottom - 40, 80, 26); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    ULONG text = RGB(30, 36, 46), dim = RGB(110, 118, 130);
    GdiFillRect(s, c, RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 30, "Text to Speech", ShColors.Heading);
    FontDrawFit(s, Apxw.FontSmall, c.left + 20, c.top + 52, "Programs that speak, and Narrator, use this voice unless they choose another.", dim, c.right - c.left - 40);
    ULONG n = Shown();
    BOOLEAN ms = FALSE;
    for (ULONG i = 0; i < n; i++) {
        SPK_VOICE_INFO vi;
        if (!SpkVoiceInfo(i, &vi)) continue;
        if (!strncmp(vi.Name, "Microsoft", 9)) ms = TRUE;
        RECT r = VoiceRect(c, i);
        ShDrawSelection(s, r, i == Voice, w->Hot == SP_VOICE + (int)i);
        LONG cx = r.left + 14, cy = r.top + 13;
        GdiRoundFrame(s, MakeRect(cx - 7, cy - 7, 14, 14), 7, RGB(110, 120, 135));
        if (i == Voice) GdiRoundRect(s, MakeRect(cx - 4, cy - 4, 8, 8), 4, ShColors.Accent, ShColors.Accent);
        FontDraw(s, Apxw.FontUi, r.left + 30, r.top + 18, vi.Name, text);
        CHAR d[64];
        _snprintf(d, sizeof(d), "%s, %s", vi.Gender, vi.Language[0] == '8' ? "English (Scotland)" : "English (United States)");
        FontDraw(s, Apxw.FontSmall, r.left + 220, r.top + 17, d, dim);
    }
    if (!ms && n < 7)
        FontDrawFit(s, Apxw.FontSmall, c.left + 20, VoiceRect(c, n).top + 17,
                    "Microsoft Sam, Mike and Mary: open msttsl.exe (Microsoft's Text-to-Speech Engine 4.0) to add them.", dim, c.right - c.left - 40);
    FontDraw(s, Apxw.FontUiBold, c.left + 20, ListBottom(c) + 24, "Voice speed", ShColors.Heading);
    ShDrawButton(s, PreviewRect(c), "Preview voice", w->Hot == SP_PREVIEW, w->Pressed == SP_PREVIEW);
    RECT r = RateRect(c);
    LONG y = r.top + 10, kx = r.left + (r.right - r.left) * (Rate + 10) / 20;
    GdiFillRect(s, MakeRect(r.left, y, r.right - r.left, 3), RGB(190, 196, 206));
    GdiFillRect(s, MakeRect(r.left, y, kx - r.left, 3), ShColors.Accent);
    for (int t = 0; t <= 20; t += 2) GdiFillRect(s, MakeRect(r.left + (r.right - r.left) * t / 20, y + 8, 1, t == 10 ? 6 : 4), RGB(150, 156, 166));
    RECT k = MakeRect(kx - 5, r.top + 1, 10, 18);
    GdiRoundRect(s, k, 3, w->Hot == SP_RATE ? RGB(235, 244, 252) : RGB(250, 250, 250), RGB(220, 224, 230));
    GdiRoundFrame(s, k, 3, RGB(110, 120, 135));
    FontDraw(s, Apxw.FontSmall, r.left - 34, y + 5, "Slow", dim);
    FontDraw(s, Apxw.FontSmall, r.right + 8, y + 5, "Fast", dim);
    FontDraw(s, Apxw.FontSmall, (r.left + r.right) / 2 - 18, y + 26, "Normal", dim);

    GdiFillRect(s, MakeRect(c.left, c.bottom - 52, c.right - c.left, 52), RGB(240, 240, 240));
    static const PCSTR btn[] = { "OK", "Cancel", "Apply" };
    for (int i = 0; i < 3; i++) ShDrawButton(s, BtnRect(c, i), btn[i], w->Hot == SP_OK + i, w->Pressed == SP_OK + i);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (ULONG i = 0; i < Shown(); i++) { RECT r = VoiceRect(c, i); if (PtInRect(&r, x, y)) return SP_VOICE + (int)i; }
    RECT r = InflateRectR(RateRect(c), 6); if (PtInRect(&r, x, y)) return SP_RATE;
    r = PreviewRect(c); if (PtInRect(&r, x, y)) return SP_PREVIEW;
    for (int i = 0; i < 3; i++) { r = BtnRect(c, i); if (PtInRect(&r, x, y)) return SP_OK + i; }
    return 0;
}

static VOID Preview(VOID)
{
    SPK_VOICE_INFO vi;
    if (!SpkVoiceInfo(Voice, &vi)) return;
    if (!PreviewOwner) PreviewOwner = SpkNewOwner();
    SpkPurge(PreviewOwner);
    CHAR t[128];
    _snprintf(t, sizeof(t), "You have selected %s as the computer's default voice.", vi.Name);
    SpkSpeak(PreviewOwner, Voice, Rate, 100, t);
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= SP_VOICE && id < SP_VOICE + MAX_SHOWN) { Voice = (ULONG)(id - SP_VOICE); Preview(); }
    else if (id == SP_RATE) { RECT r = RateRect(ShClientRect(w)); Rate = CLAMP(((x - r.left) * 20 + (r.right - r.left) / 2) / (r.right - r.left), 0, 20) - 10; }
    else if (id == SP_PREVIEW) Preview();
    else if (id == SP_OK || id == SP_APPLY) {
        SpkSetDefaults(Voice, Rate);
        OldVoice = Voice; OldRate = Rate;
        if (id == SP_OK) { ShCloseWindow(w); return; }
    } else if (id == SP_CANCEL) { if (PreviewOwner) SpkPurge(PreviewOwner); ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

static VOID Drag(PSHWINDOW w, int id, LONG x, LONG y, DRAG_PHASE Phase)
{
    UNREFERENCED_PARAMETER(Phase);
    if (id == SP_RATE) Click(w, id, x, y, FALSE);
}

static VOID Opened(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    Voice = OldVoice = SpkDefaultVoice();
    Rate = OldRate = SpkDefaultRate();
}

VOID SpeechInitialize(VOID)
{
    SHWINDOW *w = &SpeechWindow;
    w->Title = "Speech";
    w->Icon = ShIcons.Ease16 ? ShIcons.Ease16 : ShIcons.CPanel16;
    w->Rect = MakeRect(240, 90, 520 + 2 * FRAME, 430 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Drag = Drag;
    w->Opened = Opened;
}
