/*
 * gamectl.c - Control Panel > Game Controllers (Milestone 38, joy.cpl): the joysticks and gamepads
 * plugged in (drivers/usb/usbhid.c), and a test page for the one picked - its sticks as cross-hairs,
 * the other axes as bars, the D-pad, and a light for each button - updating as you move them.
 */
#include "shell.h"

SHWINDOW GameCtlWindow;

enum { GC_ROW = EL_FIRST, GC_OK = EL_FIRST + 16 };
static ULONG Sel;
static ULONG LastPacket[JOY_MAX], LastCount;

static RECT RowRect(RECT c, ULONG i) { return MakeRect(c.left + 20, c.top + 60 + (LONG)i * 28, 220, 26); }
static RECT TestRect(RECT c) { return MakeRect(c.left + 256, c.top + 44, c.right - c.left - 276, c.bottom - c.top - 108); }
static RECT OkRect(RECT c) { return MakeRect(c.right - 100, c.bottom - 40, 80, 26); }

static VOID Stick(PSURFACE s, RECT r, LONG X, LONG Y, PCSTR Label, BOOLEAN Dk)
{
    ULONG line = Dk ? RGB(70, 74, 84) : RGB(208, 212, 220), fg = Dk ? RGB(200, 204, 212) : RGB(70, 76, 88);
    GdiFillRect(s, r, Dk ? RGB(24, 25, 29) : RGB(255, 255, 255));
    GdiRoundFrame(s, r, 0, line);
    LONG cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
    GdiFillRect(s, MakeRect(cx, r.top + 1, 1, r.bottom - r.top - 2), line);
    GdiFillRect(s, MakeRect(r.left + 1, cy, r.right - r.left - 2, 1), line);
    LONG px = r.left + 4 + (LONG)((LONGLONG)(X + 32768) * (r.right - r.left - 8) / 65535);
    LONG py = r.top + 4 + (LONG)((LONGLONG)(Y + 32768) * (r.bottom - r.top - 8) / 65535);
    GdiFillRect(s, MakeRect(px - 6, py, 13, 1), ShColors.Accent);
    GdiFillRect(s, MakeRect(px, py - 6, 1, 13), ShColors.Accent);
    GdiRoundRect(s, MakeRect(px - 3, py - 3, 7, 7), 3, ShColors.Accent, ShColors.Accent);
    FontDraw(s, Apxw.FontSmall, r.left, r.bottom + 14, Label, fg);
}

static VOID Bar(PSURFACE s, RECT r, LONG V, PCSTR Label, BOOLEAN Dk)
{
    ULONG fg = Dk ? RGB(200, 204, 212) : RGB(70, 76, 88);
    FontDraw(s, Apxw.FontSmall, r.left, r.top - 4, Label, fg);
    RECT b = MakeRect(r.left + 60, r.top - 14, r.right - r.left - 60, 12);
    GdiFillRect(s, b, Dk ? RGB(50, 52, 60) : RGB(226, 229, 235));
    GdiFillRect(s, MakeRect(b.left, b.top, (LONG)((LONGLONG)(V + 32768) * (b.right - b.left) / 65535), 12), ShColors.Accent);
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    BOOLEAN dk = ShDarkApps;
    ULONG bg = dk ? RGB(32, 33, 38) : RGB(255, 255, 255), fg = dk ? RGB(236, 238, 242) : RGB(30, 36, 46), dim = dk ? RGB(150, 156, 166) : RGB(110, 118, 130);
    GdiFillRect(s, c, bg);
    FontDraw(s, Apxw.FontUiBold, c.left + 20, c.top + 30, "Installed game controllers", ShColors.Heading);
    ULONG n = JoyCount(), shown = 0;
    JOY_INFO in;
    for (ULONG i = 0; i < n; i++) {
        if (!JoyGetInfo(i, &in)) continue;
        RECT r = RowRect(c, shown++);
        ShDrawSelection(s, r, i == Sel, w->Hot == GC_ROW + (int)i);
        FontDrawFit(s, Apxw.FontUi, r.left + 8, r.top + 18, in.Name, fg, r.right - r.left - 60);
        FontDraw(s, Apxw.FontSmall, r.right - 26, r.top + 17, "OK", RGB(40, 150, 70));
    }
    if (!shown) {
        FontDraw(s, Apxw.FontUi, c.left + 24, c.top + 74, "No game controllers are plugged in.", dim);
        FontDraw(s, Apxw.FontSmall, c.left + 24, c.top + 96, "Plug in a USB joystick or gamepad", dim);
        FontDraw(s, Apxw.FontSmall, c.left + 24, c.top + 112, "and it shows up here.", dim);
    }
    RECT t = TestRect(c);
    GdiRoundFrame(s, t, 4, dk ? RGB(60, 62, 70) : RGB(214, 218, 226));
    JOY_STATE st;
    if (shown && JoyGetInfo(Sel, &in) && JoyGetState(Sel, &st)) {
        CHAR line[96];
        _snprintf(line, sizeof(line), "%u axes, %u buttons%s%s", in.Axes, in.Buttons, in.Pov ? ", D-pad" : "", in.XInput ? "  (Xbox layout)" : "");
        FontDraw(s, Apxw.FontSmall, t.left + 12, t.top + 18, line, dim);
        LONG sz = MIN(120, (t.right - t.left - 48) / 2);
        Stick(s, MakeRect(t.left + 12, t.top + 30, sz, sz), st.Axis[0], st.Axis[1], "X / Y", dk);
        BOOLEAN rIsRx = in.XInput || ((in.AxisMask & 0x18) == 0x18 && (in.AxisMask & 0x24) != 0x24);
        if ((in.AxisMask & 0x24) == 0x24 || rIsRx)
            Stick(s, MakeRect(t.left + 24 + sz, t.top + 30, sz, sz), st.Axis[rIsRx ? 3 : 2], st.Axis[rIsRx ? 4 : 5], rIsRx ? "Rx / Ry" : "Z / Rz", dk);
        static const PCSTR names[JOY_AXES] = { "X", "Y", "Z", "Rx", "Ry", "Rz", "Slider", "Dial" };
        LONG y = t.top + 30 + sz + 44;
        for (ULONG a = 2; a < JOY_AXES; a++) {
            if (!(in.AxisMask & (1u << a))) continue;
            if ((a == 2 || a == 5) && !rIsRx && (in.AxisMask & 0x24) == 0x24) continue;   /* on the second stick */
            if ((a == 3 || a == 4) && rIsRx) continue;
            Bar(s, MakeRect(t.left + 12, y, MIN(t.right - t.left - 24, 260), 16), st.Axis[a], in.XInput && a == 2 ? "LT" : in.XInput && a == 5 ? "RT" : names[a], dk);
            y += 20;
        }
        /* the D-pad: a ring with the direction lit */
        if (in.Pov) {
            LONG cx = t.right - 50, cy = t.top + 70;
            GdiRoundFrame(s, MakeRect(cx - 28, cy - 28, 56, 56), 28, dk ? RGB(90, 94, 104) : RGB(180, 186, 196));
            if (st.Pov >= 0) {
                static const LONG dx[8] = { 0, 14, 20, 14, 0, -14, -20, -14 }, dy[8] = { -20, -14, 0, 14, 20, 14, 0, -14 };
                int k = (int)((st.Pov + 2250) / 4500) & 7;
                GdiRoundRect(s, MakeRect(cx + dx[k] - 5, cy + dy[k] - 5, 11, 11), 5, ShColors.Accent, ShColors.Accent);
            }
            FontDraw(s, Apxw.FontSmall, cx - 18, cy + 44, "D-pad", dim);
        }
        /* the buttons */
        LONG bx = t.left + 12, by = MAX(y + 10, t.top + 30 + sz + 44);
        FontDraw(s, Apxw.FontSmall, bx, by, "Buttons", dim);
        static const PCSTR xbox[] = { "A", "B", "X", "Y", "LB", "RB", "Bk", "St", "LS", "RS", "G" };
        for (ULONG b = 0; b < in.Buttons && b < 32; b++) {
            LONG x = bx + (LONG)(b % 12) * 30, yy = by + 10 + (LONG)(b / 12) * 30;
            BOOLEAN on = (st.Buttons >> b) & 1;
            RECT r = MakeRect(x, yy, 24, 24);
            GdiRoundRect(s, r, 12, on ? ShColors.Accent : (dk ? RGB(50, 52, 60) : RGB(236, 238, 242)), dk ? RGB(80, 84, 94) : RGB(196, 200, 208));
            CHAR num[4];
            if (in.XInput && b < ARRAYSIZE(xbox)) strcpy(num, xbox[b]); else _snprintf(num, sizeof(num), "%u", b + 1);
            LONG tw = FontMeasure(Apxw.FontSmall, num);
            FontDraw(s, Apxw.FontSmall, x + 12 - tw / 2, yy + 16, num, on ? RGB(255, 255, 255) : fg);
        }
    } else FontDraw(s, Apxw.FontSmall, t.left + 12, t.top + 22, "Pick a controller to test it.", dim);
    ShDrawButton(s, OkRect(c), "OK", w->Hot == GC_OK, w->Pressed == GC_OK);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    JOY_INFO in;
    ULONG shown = 0;
    for (ULONG i = 0; i < JoyCount(); i++) {
        if (!JoyGetInfo(i, &in)) continue;
        RECT r = RowRect(c, shown++);
        if (PtInRect(&r, x, y)) return GC_ROW + (int)i;
    }
    RECT r = OkRect(c);
    return PtInRect(&r, x, y) ? GC_OK : 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= GC_ROW && id < GC_ROW + JOY_MAX) Sel = (ULONG)(id - GC_ROW);
    else if (id == GC_OK) { ShCloseWindow(w); return; }
    ShInvalidateWindow(w);
}

/* repaint when a controller comes, goes or moves */
static VOID Tick(PSHWINDOW w)
{
    ULONG n = JoyCount();
    BOOLEAN changed = n != LastCount;
    LastCount = n;
    for (ULONG i = 0; i < n && i < JOY_MAX; i++) {
        JOY_STATE st;
        ULONG p = JoyGetState(i, &st) ? st.Packet : 0;
        if (p != LastPacket[i]) { LastPacket[i] = p; changed = TRUE; }
    }
    JOY_INFO in;
    if (n && !JoyGetInfo(Sel, &in)) for (ULONG i = 0; i < n; i++) if (JoyGetInfo(i, &in)) { Sel = i; changed = TRUE; break; }
    if (changed) ShInvalidateWindow(w);
}

VOID GameCtlInitialize(VOID)
{
    SHWINDOW *w = &GameCtlWindow;
    w->Title = "Game Controllers";
    w->Icon = ShIcons.CPanel16;
    w->Rect = MakeRect(220, 100, 680 + 2 * FRAME, 420 + TITLE_H + FRAME);
    w->FixedSize = TRUE;
    w->NoDarkFilter = TRUE;
    w->Paint = Paint;
    w->HitTest = HitTest;
    w->Click = Click;
    w->Tick = Tick;
}
