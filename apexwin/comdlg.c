/*
 * comdlg.c - common dialogs, the counterpart of comdlg32 and MessageBox:
 *
 *   a single-line text box control (SH_EDIT)
 *   ShMessageBox   "Do you want to save changes?" style questions
 *   ShFileDialog   Open / Save As
 *   ShInputBox     one-line prompts (Go To Line, Find)
 *
 * Dialogs are modal to their owner: while one is open the owner ignores the
 * mouse and the dialog stays above it. Results come back through callbacks,
 * because the shell runs everything on one thread and never blocks.
 */
#include "shell.h"

static BOOLEAN CaretOn = TRUE;
static ULONGLONG LastBlink;

static VOID BlinkTick(PSHWINDOW w, RECT EditRect)
{
    ULONGLONG now = ShTicks();
    if (now - LastBlink < ShCaretBlink) return;
    LastBlink = now;
    CaretOn = !CaretOn;
    if (ShIsActive(w)) ShInvalidate(EditRect);
}

static VOID CenterOn(PSHWINDOW w, PSHWINDOW Owner, LONG Width, LONG Height)
{
    RECT wa = ShWorkArea(), o = Owner && Owner->Open ? Owner->Rect : wa;
    LONG x = (o.left + o.right - Width) / 2, y = (o.top + o.bottom - Height) / 2;
    x = CLAMP(x, 0, wa.right - Width);
    y = CLAMP(y, 0, wa.bottom - Height);
    w->Rect = MakeRect(x, y, Width, Height);
}

static VOID OpenModal(PSHWINDOW w, PSHWINDOW Owner)
{
    w->Owner = Owner;
    if (Owner) Owner->ModalChild = w;
    CaretOn = TRUE;
    LastBlink = ShTicks();
    ShOpenWindow(w);
}

static ULONG Utf8ToUtf16(PWCHAR Out, ULONG OutChars, PCSTR In)
{
    ULONG n = 0;
    const UCHAR *s = (const UCHAR *)In;
    while (*s && n + 1 < OutChars) {
        ULONG c = *s++;
        if (c >= 0xC0 && c < 0xE0 && (*s & 0xC0) == 0x80) c = ((c & 0x1F) << 6) | (*s++ & 0x3F);
        else if (c >= 0xE0 && c < 0xF0 && (s[0] & 0xC0) == 0x80 && (s[1] & 0xC0) == 0x80) {
            c = ((c & 0x0F) << 12) | ((s[0] & 0x3F) << 6) | (s[1] & 0x3F);
            s += 2;
        } else if (c >= 0x80) c = '?';
        Out[n++] = (WCHAR)c;
    }
    Out[n] = 0;
    return n;
}

/* ================================================================ the text box */
VOID ShEditSet(PSH_EDIT e, PCSTR Text, BOOLEAN SelectAll)
{
    strncpy(e->Text, Text ? Text : "", sizeof(e->Text) - 1);
    e->Text[sizeof(e->Text) - 1] = 0;
    e->Len = (ULONG)strlen(e->Text);
    e->Caret = e->Len;
    e->AllSelected = SelectAll && e->Len;
    e->Scroll = 0;
}

static ULONG EditPrev(PSH_EDIT e, ULONG i) { if (!i) return 0; i--; while (i && ((UCHAR)e->Text[i] & 0xC0) == 0x80) i--; return i; }
static ULONG EditNext(PSH_EDIT e, ULONG i) { if (i >= e->Len) return e->Len; i++; while (i < e->Len && ((UCHAR)e->Text[i] & 0xC0) == 0x80) i++; return i; }

static VOID EditInsert(PSH_EDIT e, PCSTR Text, ULONG Len)
{
    if (e->AllSelected) { e->Len = e->Caret = 0; e->Text[0] = 0; e->AllSelected = FALSE; }
    Len = MIN(Len, (ULONG)sizeof(e->Text) - 1 - e->Len);
    memmove(e->Text + e->Caret + Len, e->Text + e->Caret, e->Len - e->Caret + 1);
    memcpy(e->Text + e->Caret, Text, Len);
    e->Len += Len;
    e->Caret += Len;
}

BOOLEAN ShEditKey(PSH_EDIT e, PKEY_EVENT k)
{
    if (k->Ctrl && !k->E0) {
        if (k->Code == 0x1E) { e->AllSelected = e->Len != 0; e->Caret = e->Len; return TRUE; }        /* Ctrl+A */
        if ((k->Code == 0x2E || k->Code == 0x2D) && e->AllSelected && !e->Password) {                                 /* Ctrl+C, Ctrl+X */
            ShSetClipboardText(e->Text, e->Len);
            if (k->Code == 0x2D) { e->Len = e->Caret = 0; e->Text[0] = 0; e->AllSelected = FALSE; }
            return TRUE;
        }
        if (k->Code == 0x2F) {                                                                        /* Ctrl+V */
            ULONG n;
            PCSTR t = ShGetClipboardText(&n);
            if (!t) return FALSE;
            ULONG m = 0;
            while (m < n && t[m] != '\r' && t[m] != '\n') m++;
            EditInsert(e, t, m);
            return TRUE;
        }
        return FALSE;
    }
    if (k->E0) {
        switch (k->Code) {
        case 0x4B: e->Caret = e->AllSelected ? 0 : EditPrev(e, e->Caret); break;
        case 0x4D: e->Caret = e->AllSelected ? e->Len : EditNext(e, e->Caret); break;
        case 0x47: e->Caret = 0; break;
        case 0x4F: e->Caret = e->Len; break;
        case 0x53:
            if (e->AllSelected) { e->Len = e->Caret = 0; e->Text[0] = 0; }
            else if (e->Caret < e->Len) {
                ULONG n = EditNext(e, e->Caret);
                memmove(e->Text + e->Caret, e->Text + n, e->Len - n + 1);
                e->Len -= n - e->Caret;
            }
            break;
        default: return FALSE;
        }
        e->AllSelected = FALSE;
        return TRUE;
    }
    if (k->Ch == '\b') {
        if (e->AllSelected) { e->Len = e->Caret = 0; e->Text[0] = 0; e->AllSelected = FALSE; }
        else if (e->Caret) {
            ULONG p = EditPrev(e, e->Caret);
            memmove(e->Text + p, e->Text + e->Caret, e->Len - e->Caret + 1);
            e->Len -= e->Caret - p;
            e->Caret = p;
        }
        return TRUE;
    }
    if (k->Ch >= 32 && k->Ch < 127) { CHAR c = k->Ch; EditInsert(e, &c, 1); return TRUE; }
    return FALSE;
}

static LONG EditMeasure(PSH_EDIT e, ULONG Upto)
{
    if (e->Password) {                      /* one dot per character */
        LONG n = 0;
        for (ULONG i = 0; i < Upto; i++) if (((UCHAR)e->Text[i] & 0xC0) != 0x80) n++;
        return n * 9;
    }
    CHAR t[260];
    memcpy(t, e->Text, Upto);
    t[Upto] = 0;
    return FontMeasure(Apxw.FontUi, t);
}

VOID ShEditClick(PSH_EDIT e, RECT r, LONG x)
{
    LONG target = x - (r.left + 5) + e->Scroll;
    ULONG best = 0;
    LONG bestd = 0x7FFFFFFF;
    for (ULONG i = 0;; i = EditNext(e, i)) {
        LONG d = EditMeasure(e, i) - target;
        if (d < 0) d = -d;
        if (d < bestd) { bestd = d; best = i; }
        if (i >= e->Len) break;
    }
    e->Caret = best;
    e->AllSelected = FALSE;
}

static VOID EditPaintEx(PSURFACE s, RECT r, PSH_EDIT e, BOOLEAN Focused, BOOLEAN Caret, BOOLEAN Frame);
VOID ShEditPaint(PSURFACE s, RECT r, PSH_EDIT e, BOOLEAN Focused, BOOLEAN Caret) { EditPaintEx(s, r, e, Focused, Caret, TRUE); }
/* just the text and the caret, for boxes that draw their own outline (the login screens) */
VOID ShEditPaintBare(PSURFACE s, RECT r, PSH_EDIT e, BOOLEAN Focused, BOOLEAN Caret) { EditPaintEx(s, r, e, Focused, Caret, FALSE); }

static VOID EditPaintEx(PSURFACE s, RECT r, PSH_EDIT e, BOOLEAN Focused, BOOLEAN Caret, BOOLEAN Frame)
{
    if (Frame) {
        GdiFillRect(s, r, RGB(255, 255, 255));
        GdiGradientRect(s, MakeRect(r.left, r.top, r.right - r.left, 3), ARGB(24, 0, 0, 0), ARGB(0, 0, 0, 0));
        GdiRoundFrame(s, r, 2, Focused ? ShColors.SelBorder : RGB(171, 173, 179));
    }
    LONG inner = r.right - r.left - 10;
    LONG cx = EditMeasure(e, e->Caret);
    if (cx - e->Scroll > inner) e->Scroll = cx - inner;
    if (cx < e->Scroll) e->Scroll = cx;
    if (e->Scroll < 0) e->Scroll = 0;
    RECT clip = s->Clip, tc;
    if (!IntersectRect(&tc, &clip, &(RECT){ r.left + 2, r.top + 2, r.right - 2, r.bottom - 2 })) return;
    GdiSetClip(s, &tc);
    LONG x = r.left + 5 - e->Scroll, base = r.top + (r.bottom - r.top) / 2 + 5;
    if (e->AllSelected && Focused) {
        LONG w = FontMeasure(Apxw.FontUi, e->Text);
        if (e->Password) w = EditMeasure(e, e->Len);
        GdiFillRect(s, MakeRect(x, r.top + 4, w, r.bottom - r.top - 8), ShColors.Accent);
        if (e->Password) for (LONG i = 0; i < w / 9; i++) GdiRoundRect(s, MakeRect(x + i * 9 + 1, base - 8, 7, 7), 3, RGB(255, 255, 255), RGB(255, 255, 255));
        else FontDraw(s, Apxw.FontUi, x, base, e->Text, RGB(255, 255, 255));
    } else {
        if (e->Password) {
            LONG n = EditMeasure(e, e->Len) / 9;
            for (LONG i = 0; i < n; i++) GdiRoundRect(s, MakeRect(x + i * 9 + 1, base - 8, 7, 7), 3, RGB(30, 30, 30), RGB(30, 30, 30));
        } else FontDraw(s, Apxw.FontUi, x, base, e->Text, RGB(16, 16, 16));
        if (Focused && Caret) GdiFillRect(s, MakeRect(x + cx, r.top + 5, 1, r.bottom - r.top - 10), RGB(0, 0, 0));
    }
    GdiSetClip(s, &clip);
}

/* ================================================================ message box */
SHWINDOW MsgBoxWindow;

enum { MB_EL_BUTTON = EL_FIRST };   /* + index */

static struct {
    CHAR Title[96];
    CHAR Lines[14][96];
    ULONG LineCount;
    SH_MB_ICON Icon;
    CHAR Buttons[3][24];
    int Count, Default, Cancel, Focus;
    SH_MSGBOX_CALLBACK Callback;
    PVOID Context;
} Mb;

static LONG MbButtonWidth(int i) { return MAX(92, FontMeasure(Apxw.FontUi, Mb.Buttons[i]) + 28); }

static RECT MbButtonRect(RECT c, int i)
{
    LONG right = c.right - 12;
    for (int j = Mb.Count - 1; j > i; j--) right -= MbButtonWidth(j) + 8;
    return MakeRect(right - MbButtonWidth(i), c.bottom - 38, MbButtonWidth(i), 26);
}

static VOID DrawMbIcon(PSURFACE s, LONG x, LONG y, SH_MB_ICON Icon)
{
    if (Icon == MB_ICON_NONE) return;
    PAPXIMAGE img = Icon == MB_ICON_ERROR ? ShIcons.MbError : Icon == MB_ICON_WARNING ? ShIcons.MbWarn
                  : Icon == MB_ICON_QUESTION ? ShIcons.MbQuestion : ShIcons.MbInfo;
    if (img) { GdiDrawImage(s, img, x, y, 255); return; }
    RECT r = MakeRect(x, y, 32, 32);
    PCSTR glyph = "i";
    if (Icon == MB_ICON_WARNING) {
        for (LONG row = 0; row < 30; row++) {               /* a yellow triangle */
            LONG half = row / 2 + 1;
            GdiFillRect(s, MakeRect(x + 16 - half, y + 1 + row, half * 2, 1),
                        ShMix(RGB(255, 222, 80), RGB(240, 170, 20), (ULONG)(row * 8)));
        }
        GdiLine(s, x + 16, y + 1, x + 1, y + 31, RGB(170, 110, 0));
        GdiLine(s, x + 16, y + 1, x + 31, y + 31, RGB(170, 110, 0));
        GdiFillRect(s, MakeRect(x + 1, y + 30, 31, 1), RGB(170, 110, 0));
        GdiFillRect(s, MakeRect(x + 15, y + 11, 3, 11), RGB(40, 30, 0));
        GdiFillRect(s, MakeRect(x + 15, y + 24, 3, 3), RGB(40, 30, 0));
        return;
    }
    ULONG top = RGB(110, 170, 240), bottom = RGB(20, 90, 200);
    if (Icon == MB_ICON_ERROR) { top = RGB(250, 120, 100); bottom = RGB(200, 30, 20); glyph = "\xC3\x97"; }
    if (Icon == MB_ICON_QUESTION) glyph = "?";
    GdiRoundRect(s, r, 16, top, bottom);
    GdiRoundRect(s, MakeRect(x + 6, y + 3, 20, 11), 6, ARGB(150, 255, 255, 255), ARGB(20, 255, 255, 255));
    GdiRoundFrame(s, r, 16, ARGB(120, 0, 0, 0));
    LONG gw = FontMeasure(Apxw.FontUiBold, glyph);
    FontDraw(s, Apxw.FontUiBold, x + 16 - gw / 2, y + 21, glyph, RGB(255, 255, 255));
}

static VOID MbPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    LONG tx = c.left + (Mb.Icon ? 62 : 18);
    DrawMbIcon(s, c.left + 18, c.top + 18, Mb.Icon);
    for (ULONG i = 0; i < Mb.LineCount; i++)
        FontDraw(s, Apxw.FontUi, tx, c.top + 30 + i * 19 + (Mb.LineCount == 1 ? 4 : 0), Mb.Lines[i],
                 i == 0 && Mb.LineCount > 1 && Mb.Icon == MB_ICON_QUESTION ? ShColors.Heading : RGB(20, 20, 20));
    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    for (int i = 0; i < Mb.Count; i++) {
        RECT b = MbButtonRect(c, i);
        ShDrawButton(s, b, Mb.Buttons[i], w->Hot == MB_EL_BUTTON + i || i == Mb.Focus, w->Pressed == MB_EL_BUTTON + i);
        if (i == Mb.Focus) GdiRoundFrame(s, InflateRectR(b, -3), 1, ARGB(110, 0, 0, 0));
    }
}

static int MbHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < Mb.Count; i++) { RECT r = MbButtonRect(c, i); if (PtInRect(&r, x, y)) return MB_EL_BUTTON + i; }
    return 0;
}

static VOID MbFinish(int Button)
{
    SH_MSGBOX_CALLBACK cb = Mb.Callback;
    PVOID ctx = Mb.Context;
    Mb.Callback = NULL;
    ShCloseWindow(&MsgBoxWindow);            /* close first: the callback may open another dialog */
    if (cb) cb(ctx, Button);
}

static VOID MbClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id >= MB_EL_BUTTON && id < MB_EL_BUTTON + Mb.Count) MbFinish(id - MB_EL_BUTTON);
}

static VOID MbKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C) { MbFinish(Mb.Focus); return; }
    if (k->Code == 0x01 && !k->E0) { MbFinish(Mb.Cancel); return; }
    if ((k->Code == 0x0F && !k->E0) || (k->E0 && (k->Code == 0x4D || k->Code == 0x4B))) {
        int dir = (k->Code == 0x4B || (k->Code == 0x0F && k->Shift)) ? -1 : 1;
        Mb.Focus = (Mb.Focus + dir + Mb.Count) % Mb.Count;
        ShInvalidateWindow(w);
        return;
    }
    /* the first letter of a button presses it (S = Save, N = Don't Save...) */
    if (k->Ch && !k->Ctrl)
        for (int i = 0; i < Mb.Count; i++) {
            CHAR a = Mb.Buttons[i][0], b = k->Ch;
            if (a >= 'a' && a <= 'z') a -= 32;
            if (b >= 'a' && b <= 'z') b -= 32;
            if (a == b) { MbFinish(i); return; }
        }
}

static BOOLEAN MbQueryClose(PSHWINDOW w)
{
    UNREFERENCED_PARAMETER(w);
    MbFinish(Mb.Cancel);
    return FALSE;                            /* MbFinish already closed it */
}

/* word-wrap Text into Mb.Lines at MaxWidth pixels; '\n' forces a break */
static LONG MbWrap(PCSTR Text, LONG MaxWidth)
{
    Mb.LineCount = 0;
    LONG widest = 0;
    PCSTR p = Text;
    while (*p && Mb.LineCount < ARRAYSIZE(Mb.Lines)) {
        CHAR line[96];
        ULONG n = 0, lastSpace = 0;
        PCSTR lastSpaceP = NULL;
        line[0] = 0;                            /* an empty line ("\n\n") stays empty */
        while (*p && *p != '\n' && n < sizeof(line) - 1) {
            line[n++] = *p;
            line[n] = 0;
            if (*p == ' ') { lastSpace = n - 1; lastSpaceP = p; }
            if (FontMeasure(Apxw.FontUi, line) > MaxWidth && lastSpaceP) {
                n = lastSpace;
                line[n] = 0;
                p = lastSpaceP;
                break;
            }
            p++;
        }
        if (*p == '\n' || *p == ' ') p++;
        strcpy(Mb.Lines[Mb.LineCount++], line);
        widest = MAX(widest, FontMeasure(Apxw.FontUi, line));
    }
    return widest;
}

VOID ShMessageBox(PSHWINDOW Owner, PCSTR Title, PCSTR Text, SH_MB_ICON Icon, PCSTR const *Buttons, int Count,
                  int Default, int Cancel, SH_MSGBOX_CALLBACK Callback, PVOID Context)
{
    if (MsgBoxWindow.Open) MbFinish(Mb.Cancel);
    strncpy(Mb.Title, Title, sizeof(Mb.Title) - 1);
    Mb.Icon = Icon;
    Mb.Count = CLAMP(Count, 1, 3);
    for (int i = 0; i < Mb.Count; i++) { strncpy(Mb.Buttons[i], Buttons[i], sizeof(Mb.Buttons[i]) - 1); Mb.Buttons[i][23] = 0; }
    Mb.Default = Mb.Focus = CLAMP(Default, 0, Mb.Count - 1);
    Mb.Cancel = CLAMP(Cancel, 0, Mb.Count - 1);
    Mb.Callback = Callback;
    Mb.Context = Context;
    LONG textW = MbWrap(Text, 380);
    LONG bw = 0;
    for (int i = 0; i < Mb.Count; i++) bw += MbButtonWidth(i) + 8;
    LONG cw = MAX(textW + (Icon ? 62 : 18) + 30, bw + 22);
    cw = MAX(cw, 300);
    LONG textH = MAX((LONG)Mb.LineCount * 19, Icon ? 36 : 19);
    LONG ch = 22 + textH + 26 + 50;
    MsgBoxWindow.Title = Mb.Title;
    CenterOn(&MsgBoxWindow, Owner, cw + 2 * FRAME, ch + TITLE_H + FRAME);
    OpenModal(&MsgBoxWindow, Owner);
    if (ShNarratorOn) {                                  /* Narrator reads the whole message, and the buttons (Milestone 37) */
        CHAR say[700];
        ULONG n = (ULONG)_snprintf(say, sizeof(say), "%s. %s. Buttons:", Title, Text);
        for (int i = 0; i < Mb.Count && n + 30 < sizeof(say); i++) n += (ULONG)_snprintf(say + n, sizeof(say) - n, " %s,", Mb.Buttons[i]);
        ShSpeak(say);
        ShNarratorSpoken(&MsgBoxWindow);
    }
    /* each kind of message has its own system sound, like MessageBeep */
    if (Icon == MB_ICON_ERROR) ShPlaySound(SND_CRITICAL);
    else if (Icon == MB_ICON_WARNING) ShPlaySound(SND_EXCLAIM);
    else if (Icon == MB_ICON_INFO) ShPlaySound(SND_ASTERISK);
    else if (Icon == MB_ICON_QUESTION) ShPlaySound(SND_QUESTION);
}

VOID ShErrorBox(PSHWINDOW Owner, PCSTR Title, PCSTR Text)
{
    static PCSTR const ok[] = { "OK" };
    ShMessageBox(Owner, Title, Text, MB_ICON_ERROR, ok, 1, 0, 0, NULL, NULL);
}

/* NTSTATUS -> a sentence a person can act on */
VOID ShStatusText(NTSTATUS Status, PCHAR Out, ULONG Size)
{
    PCSTR t;
    switch (Status) {
    case STATUS_ACCESS_DENIED: t = "Access is denied."; break;
    case STATUS_DISK_FULL: t = "There is not enough space on the disk."; break;
    case STATUS_MEDIA_WRITE_PROTECTED: t = "The drive is read-only (write-protected)."; break;
    case STATUS_OBJECT_NAME_INVALID: t = "A file name can't contain any of these characters: \\ / : * ? \" < > |"; break;
    case STATUS_OBJECT_NAME_COLLISION: t = "There is already a file or folder with that name."; break;
    case STATUS_OBJECT_NAME_NOT_FOUND: t = "The system cannot find the file specified."; break;
    case STATUS_OBJECT_PATH_NOT_FOUND: t = "The system cannot find the path specified."; break;
    case STATUS_NO_SUCH_DEVICE: case STATUS_DEVICE_NOT_READY: t = "The device is not ready."; break;
    case STATUS_INSUFFICIENT_RESOURCES: case STATUS_NO_MEMORY: t = "There is not enough memory to complete this operation."; break;
    case STATUS_DIRECTORY_NOT_EMPTY: t = "The folder is not empty."; break;
    case STATUS_CANNOT_DELETE: t = "The item is read-only and can't be deleted."; break;
    case STATUS_NOT_A_DIRECTORY: t = "The path is not a folder."; break;
    case STATUS_FILE_IS_A_DIRECTORY: t = "The item is a folder, not a file."; break;
    case STATUS_DEVICE_DATA_ERROR: t = "Data error (cyclic redundancy check)."; break;
    case STATUS_INVALID_PARAMETER: t = "The parameter is incorrect."; break;
    case STATUS_CANCELLED: t = "The operation was cancelled."; break;
    case STATUS_NOT_SUPPORTED: t = "The request is not supported."; break;
    default: _snprintf(Out, Size, "An unexpected error occurred (error 0x%08X).", (ULONG)Status); return;
    }
    strncpy(Out, t, Size - 1);
    Out[Size - 1] = 0;
}

/* ================================================================ input box */
SHWINDOW InputWindow;

enum { IN_EL_OK = EL_FIRST, IN_EL_CANCEL, IN_EL_EDIT, IN_EL_CHECK };

static struct {
    CHAR Title[64], Prompt[96], Ok[24], CheckText[64];
    BOOLEAN HasCheck, Checked;
    SH_EDIT Edit;
    SH_INPUT_CALLBACK Callback;
    PVOID Context;
} In;

static RECT InEditRect(RECT c) { return MakeRect(c.left + 16, c.top + 40, c.right - c.left - 32, 26); }
static RECT InCheckRect(RECT c) { return MakeRect(c.left + 16, c.top + 76, 220, 18); }
static RECT InButtonRect(RECT c, int id)
{
    return id == IN_EL_OK ? MakeRect(c.right - 196, c.bottom - 38, 86, 26) : MakeRect(c.right - 102, c.bottom - 38, 86, 26);
}

static VOID InPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    FontDraw(s, Apxw.FontUi, c.left + 16, c.top + 26, In.Prompt, RGB(20, 20, 20));
    ShEditPaint(s, InEditRect(c), &In.Edit, ShIsActive(w), CaretOn);
    if (In.HasCheck) {
        RECT ck = InCheckRect(c);
        ShDrawCheckbox(s, ck.left, ck.top + 2, In.Checked, w->Hot == IN_EL_CHECK);
        FontDraw(s, Apxw.FontUi, ck.left + 22, ck.top + 14, In.CheckText, RGB(20, 20, 20));
    }
    RECT f = { c.left, c.bottom - 50, c.right, c.bottom };
    GdiFillRect(s, f, RGB(240, 240, 240));
    GdiFillRect(s, MakeRect(f.left, f.top, f.right - f.left, 1), RGB(223, 223, 223));
    ShDrawButton(s, InButtonRect(c, IN_EL_OK), In.Ok, TRUE, w->Pressed == IN_EL_OK);
    ShDrawButton(s, InButtonRect(c, IN_EL_CANCEL), "Cancel", w->Hot == IN_EL_CANCEL, w->Pressed == IN_EL_CANCEL);
}

static int InHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = InButtonRect(c, IN_EL_OK);
    if (PtInRect(&r, x, y)) return IN_EL_OK;
    r = InButtonRect(c, IN_EL_CANCEL);
    if (PtInRect(&r, x, y)) return IN_EL_CANCEL;
    r = InEditRect(c);
    if (PtInRect(&r, x, y)) return IN_EL_EDIT;
    r = InCheckRect(c);
    if (In.HasCheck && PtInRect(&r, x, y)) return IN_EL_CHECK;
    return 0;
}

static VOID InFinish(BOOLEAN Ok)
{
    SH_INPUT_CALLBACK cb = In.Callback;
    In.Callback = NULL;
    ShCloseWindow(&InputWindow);
    if (cb) cb(In.Context, Ok ? In.Edit.Text : NULL, In.Checked);
}

static VOID InClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == IN_EL_OK) InFinish(TRUE);
    else if (id == IN_EL_CANCEL) InFinish(FALSE);
    else if (id == IN_EL_CHECK) In.Checked = !In.Checked;
    else if (id == IN_EL_EDIT) ShEditClick(&In.Edit, InEditRect(ShClientRect(w)), x);
    ShInvalidateWindow(w);
}

static VOID InKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x1C) { InFinish(TRUE); return; }
    if (k->Code == 0x01 && !k->E0) { InFinish(FALSE); return; }
    if (ShEditKey(&In.Edit, k)) { CaretOn = TRUE; LastBlink = ShTicks(); }
    ShInvalidateWindow(w);
}

static VOID InTick(PSHWINDOW w) { if (!w->Minimized) BlinkTick(w, InEditRect(ShClientRect(w))); }
static BOOLEAN InQueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); InFinish(FALSE); return FALSE; }

VOID ShInputBox(PSHWINDOW Owner, PCSTR Title, PCSTR Prompt, PCSTR Initial, PCSTR OkText,
                PCSTR CheckText, BOOLEAN Checked, SH_INPUT_CALLBACK Callback, PVOID Context)
{
    if (InputWindow.Open) InFinish(FALSE);
    strncpy(In.Title, Title, sizeof(In.Title) - 1);
    strncpy(In.Prompt, Prompt, sizeof(In.Prompt) - 1);
    strncpy(In.Ok, OkText ? OkText : "OK", sizeof(In.Ok) - 1);
    In.HasCheck = CheckText != NULL;
    if (CheckText) strncpy(In.CheckText, CheckText, sizeof(In.CheckText) - 1);
    In.Checked = Checked;
    ShEditSet(&In.Edit, Initial, TRUE);
    In.Callback = Callback;
    In.Context = Context;
    InputWindow.Title = In.Title;
    LONG ch = In.HasCheck ? 156 : 132;
    CenterOn(&InputWindow, Owner, 380, ch + TITLE_H + FRAME);
    OpenModal(&InputWindow, Owner);
}

/* ================================================================ Open / Save As */
SHWINDOW FileDlgWindow;

#define FD_MAX      256
#define FD_ROW      22

enum { FD_EL_UP = EL_FIRST, FD_EL_OK, FD_EL_CANCEL, FD_EL_EDIT, FD_EL_LIST, FD_EL_ROW = 100 };

typedef struct _FD_ENTRY {
    WCHAR Name[128];
    CHAR Utf8[160];
    BOOLEAN Dir, Drive, Cd;
    ULONGLONG Size;
    LARGE_INTEGER Mtime;
} FD_ENTRY;

static struct {
    BOOLEAN Save;
    CHAR Title[48];
    WCHAR Folder[260];          /* L"" = Computer */
    WCHAR LastFolder[260];
    FD_ENTRY *Entries;
    ULONG Count;
    LONG Selected, Scroll;
    SH_EDIT Name;
    SH_FILEDLG_CALLBACK Callback;
    PVOID Context;
    WCHAR Pending[260];         /* the path waiting for "replace?" */
    WCHAR DefExt[8];            /* added when a saved name has no extension */
    CHAR Hint[96];
    BOOLEAN FolderMode;         /* choosing a folder (Milestone 33): only folders are listed */
} Fd;

static RECT FdListRect(RECT c) { return (RECT){ c.left + 10, c.top + 44, c.right - 10, c.bottom - 92 }; }
static RECT FdUpRect(RECT c) { return MakeRect(c.left + 10, c.top + 9, 28, 26); }
static RECT FdAddrRect(RECT c) { return (RECT){ c.left + 46, c.top + 10, c.right - 10, c.top + 34 }; }
static RECT FdEditRect(RECT c) { return (RECT){ c.left + 92, c.bottom - 80, c.right - 10, c.bottom - 54 }; }
static RECT FdButtonRect(RECT c, int id)
{
    return id == FD_EL_OK ? MakeRect(c.right - 196, c.bottom - 40, 88, 28) : MakeRect(c.right - 100, c.bottom - 40, 88, 28);
}
static LONG FdVisibleRows(RECT c) { RECT l = FdListRect(c); return (l.bottom - l.top - 24) / FD_ROW; }

static VOID JoinW(PWCHAR Out, ULONG Chars, PCWSTR Dir, PCWSTR Name)
{
    SIZE_T n = wcslen(Dir);
    if (n >= Chars) n = Chars - 1;
    memcpy(Out, Dir, n * 2);
    if (n && Out[n - 1] != '\\' && n + 1 < Chars) Out[n++] = '\\';
    SIZE_T m = wcslen(Name);
    if (n + m >= Chars) m = Chars - 1 - n;
    memcpy(Out + n, Name, m * 2);
    Out[n + m] = 0;
}

static int FdCompare(FD_ENTRY *a, FD_ENTRY *b)
{
    if (a->Dir != b->Dir) return a->Dir ? -1 : 1;
    return _stricmp(a->Utf8, b->Utf8);
}

static VOID FdLoad(VOID)
{
    Fd.Count = 0;
    Fd.Selected = -1;
    Fd.Scroll = 0;
    if (!Fd.Folder[0]) {
        for (WCHAR l = 'C'; l <= 'J'; l++) {
            WCHAR root[] = L"X:\\";
            root[0] = l;
            HANDLE h;
            if (!NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE))) continue;
            FD_ENTRY *e = &Fd.Entries[Fd.Count++];
            memset(e, 0, sizeof(*e));
            FILE_FS_VOLUME_INFORMATION vi;
            FILE_FS_ATTRIBUTE_INFORMATION ai;
            CHAR label[40] = "";
            if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation)))
                e->Cd = (ai.FileSystemAttributes & FILE_READ_ONLY_VOLUME) != 0;
            if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &vi, sizeof(vi), FileFsVolumeInformation)))
                ShUtf16ToUtf8(label, sizeof(label), vi.VolumeLabel, vi.VolumeLabelLength / 2);
            ZwClose(h);
            e->Dir = e->Drive = TRUE;
            wcscpy(e->Name, root);
            _snprintf(e->Utf8, sizeof(e->Utf8), "%s (%c:)", label[0] ? label : e->Cd ? "CD Drive" : "Local Disk", (CHAR)l);
        }
        return;
    }
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Fd.Folder, FILE_DIRECTORY_FILE))) { Fd.Folder[0] = 0; FdLoad(); return; }
    PUCHAR buf = ExAllocatePoolWithTag(NonPagedPool, 8192, 'glDF');
    BOOLEAN restart = TRUE;
    ULONG got;
    while (buf && Fd.Count < FD_MAX && NT_SUCCESS(ZwQueryDirectoryFile(h, buf, 8192, FALSE, restart, &got))) {
        restart = FALSE;
        PFILE_DIRECTORY_INFORMATION d = (PFILE_DIRECTORY_INFORMATION)buf;
        for (;;) {
            if (Fd.Count >= FD_MAX) break;
            FD_ENTRY *e = &Fd.Entries[Fd.Count++];
            memset(e, 0, sizeof(*e));
            ULONG n = MIN(d->FileNameLength / 2, (ULONG)ARRAYSIZE(e->Name) - 1);
            memcpy(e->Name, d->FileName, n * 2);
            e->Name[n] = 0;
            ShUtf16ToUtf8(e->Utf8, sizeof(e->Utf8), e->Name, n);
            e->Dir = (d->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            e->Size = d->EndOfFile.QuadPart;
            e->Mtime = d->LastWriteTime;
            if ((e->Name[0] == '.' && (!e->Name[1] || (e->Name[1] == '.' && !e->Name[2]))) ||
                (d->FileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) || (Fd.FolderMode && !e->Dir))
                Fd.Count--;                     /* skip . .. and hidden/system entries */
            if (!d->NextEntryOffset) break;
            d = (PFILE_DIRECTORY_INFORMATION)((PUCHAR)d + d->NextEntryOffset);
        }
    }
    if (buf) ExFreePool(buf);
    ZwClose(h);
    for (ULONG i = 1; i < Fd.Count; i++)        /* insertion sort: folders first, then by name */
        for (ULONG j = i; j > 0 && FdCompare(&Fd.Entries[j], &Fd.Entries[j - 1]) < 0; j--) {
            FD_ENTRY t = Fd.Entries[j];
            Fd.Entries[j] = Fd.Entries[j - 1];
            Fd.Entries[j - 1] = t;
        }
}

static VOID FdNavigate(PCWSTR Folder)
{
    wcsncpy(Fd.Folder, Folder, ARRAYSIZE(Fd.Folder) - 1);
    Fd.Folder[ARRAYSIZE(Fd.Folder) - 1] = 0;
    FdLoad();
    ShInvalidateWindow(&FileDlgWindow);
}

static VOID FdUp(VOID)
{
    if (!Fd.Folder[0]) return;
    SIZE_T n = wcslen(Fd.Folder);
    if (n <= 3) { FdNavigate(L""); return; }     /* "C:\" -> Computer */
    WCHAR p[260];
    wcscpy(p, Fd.Folder);
    if (p[n - 1] == '\\') p[--n] = 0;
    while (n && p[n - 1] != '\\') n--;
    p[n > 3 ? n - 1 : n] = 0;
    FdNavigate(p);
}

static VOID FdFinish(PCWSTR Path)
{
    SH_FILEDLG_CALLBACK cb = Fd.Callback;
    Fd.Callback = NULL;
    if (Path && Fd.Folder[0]) wcscpy(Fd.LastFolder, Fd.Folder);
    WCHAR copy[260];
    if (Path) wcscpy(copy, Path);
    ShCloseWindow(&FileDlgWindow);
    if (cb) cb(Fd.Context, Path ? copy : NULL);
}

static VOID FdReplaceAnswer(PVOID Ctx, int Button)
{
    UNREFERENCED_PARAMETER(Ctx);
    if (Button == 0) FdFinish(Fd.Pending);
}

static VOID FdError(PCSTR Text, SH_MB_ICON Icon)
{
    static PCSTR const ok[] = { "OK" };
    ShMessageBox(&FileDlgWindow, Fd.FolderMode ? Fd.Title : Fd.Save ? "Save As" : "Open", Text, Icon, ok, 1, 0, 0, NULL, NULL);
}

static BOOLEAN IsDirectory(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static BOOLEAN FileExists(PCWSTR Path)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_NON_DIRECTORY_FILE))) return FALSE;
    ZwClose(h);
    return TRUE;
}

static BOOLEAN ReadOnlyVolume(PCWSTR Path)
{
    WCHAR root[] = L"X:\\";
    root[0] = Path[0];
    HANDLE h;
    BOOLEAN ro = FALSE;
    FILE_FS_ATTRIBUTE_INFORMATION ai;
    if (NT_SUCCESS(ZwOpenFile(&h, root, FILE_DIRECTORY_FILE))) {
        if (NT_SUCCESS(ZwQueryVolumeInformationFile(h, &ai, sizeof(ai), FileFsAttributeInformation)))
            ro = (ai.FileSystemAttributes & FILE_READ_ONLY_VOLUME) != 0;
        ZwClose(h);
    }
    return ro;
}

static VOID FdAccept(VOID)
{
    /* trim spaces */
    while (Fd.Name.Len && Fd.Name.Text[Fd.Name.Len - 1] == ' ') Fd.Name.Text[--Fd.Name.Len] = 0;
    PCSTR name = Fd.Name.Text;
    while (*name == ' ') name++;
    if (Fd.FolderMode) {
        WCHAR path[260];
        if (*name) {
            WCHAR w[260];
            Utf8ToUtf16(w, ARRAYSIZE(w), name);
            if (w[0] && w[1] == ':') { wcscpy(path, w); if (!path[2]) wcscat(path, L"\\"); }
            else if (Fd.Folder[0]) JoinW(path, ARRAYSIZE(path), Fd.Folder, w);
            else path[0] = 0;
        } else if (Fd.Selected >= 0 && Fd.Entries[Fd.Selected].Dir) {
            FD_ENTRY *e = &Fd.Entries[Fd.Selected];
            if (e->Drive) wcscpy(path, e->Name);
            else JoinW(path, ARRAYSIZE(path), Fd.Folder, e->Name);
        } else wcscpy(path, Fd.Folder);
        if (!path[0] || !IsDirectory(path)) { FdError(path[0] ? "That folder doesn't exist. Check the name and try again." : "Choose a folder first.", MB_ICON_WARNING); return; }
        FdFinish(path);
        return;
    }
    if (!*name) {
        if (Fd.Selected >= 0 && Fd.Entries[Fd.Selected].Dir) {
            FD_ENTRY *e = &Fd.Entries[Fd.Selected];
            if (e->Drive) FdNavigate(e->Name);
            else { WCHAR p[260]; JoinW(p, 260, Fd.Folder, e->Name); FdNavigate(p); }
        }
        return;
    }
    WCHAR wname[260], path[260];
    Utf8ToUtf16(wname, ARRAYSIZE(wname), name);
    BOOLEAN absolute = wname[0] && wname[1] == ':';
    if (absolute) wcscpy(path, wname);
    else if (!Fd.Folder[0]) { FdError("Choose a drive first: double-click Local Disk (C:).", MB_ICON_INFO); return; }
    else JoinW(path, ARRAYSIZE(path), Fd.Folder, wname);
    if (absolute && wcslen(path) == 2) wcscat(path, L"\\");

    if (IsDirectory(path)) {                    /* typed a folder name: go there */
        FdNavigate(path);
        ShEditSet(&Fd.Name, "", FALSE);
        return;
    }
    for (PCWSTR p = wname; *p; p++)
        if (*p == '*' || *p == '?' || *p == '"' || *p == '<' || *p == '>' || *p == '|' || (*p == ':' && p != wname + 1)) {
            FdError("The file name is not valid. A name can't contain any of these characters:\n\\ / : * ? \" < > |",
                    MB_ICON_WARNING);
            return;
        }
    if (!Fd.Save) {
        if (!FileExists(path)) {
            CHAR m[300];
            _snprintf(m, sizeof(m), "%s\nFile not found.\nCheck the file name and try again.", name);
            FdError(m, MB_ICON_WARNING);
            return;
        }
        FdFinish(path);
        return;
    }
    /* Save As: the caller's extension is added when there is none (Notepad: .txt) */
    PCWSTR leaf = path;
    for (PCWSTR p = path; *p; p++) if (*p == '\\') leaf = p + 1;
    BOOLEAN hasDot = FALSE;
    for (PCWSTR p = leaf; *p; p++) if (*p == '.') hasDot = TRUE;
    if (!hasDot && Fd.DefExt[0] && wcslen(path) + wcslen(Fd.DefExt) < ARRAYSIZE(path)) wcscat(path, Fd.DefExt);
    if (ReadOnlyVolume(path)) {
        CHAR m[160];
        _snprintf(m, sizeof(m), "Drive %c: is read-only (it's a CD).\nChoose a folder on drive C: instead.", (CHAR)path[0]);
        FdError(m, MB_ICON_WARNING);
        return;
    }
    if (FileExists(path)) {
        wcscpy(Fd.Pending, path);
        CHAR leafUtf8[200], m[300];
        for (PCWSTR p = path; *p; p++) if (*p == '\\') leaf = p + 1;
        ShUtf16ToUtf8(leafUtf8, sizeof(leafUtf8), leaf, (ULONG)wcslen(leaf));
        _snprintf(m, sizeof(m), "%s already exists.\nDo you want to replace it?", leafUtf8);
        static PCSTR const yn[] = { "Yes", "No" };
        ShMessageBox(&FileDlgWindow, "Confirm Save As", m, MB_ICON_WARNING, yn, 2, 1, 1, FdReplaceAnswer, NULL);
        return;
    }
    FdFinish(path);
}

static VOID FdPaint(PSHWINDOW w, PSURFACE s, RECT c)
{
    /* up button */
    RECT u = FdUpRect(c);
    BOOLEAN upOk = Fd.Folder[0] != 0;
    ULONG acc = ShColors.Accent;
    GdiRoundRect(s, u, 13, upOk ? ShMix(acc, RGB(255, 255, 255), w->Hot == FD_EL_UP ? 120 : 60) : RGB(190, 200, 212),
                 upOk ? ShMix(acc, RGB(0, 0, 0), 40) : RGB(160, 170, 182));
    GdiRoundRect(s, MakeRect(u.left + 3, u.top + 2, u.right - u.left - 6, 10), 5, ARGB(140, 255, 255, 255), ARGB(20, 255, 255, 255));
    GdiRoundFrame(s, u, 13, ARGB(160, 10, 40, 90));
    LONG gw = FontMeasure(Apxw.FontUiBold, "\xE2\x86\x91");
    FontDraw(s, Apxw.FontUiBold, u.left + (u.right - u.left - gw) / 2, u.top + 18, "\xE2\x86\x91", RGB(255, 255, 255));

    /* address */
    RECT a = FdAddrRect(c);
    GdiRoundRect(s, a, 3, RGB(255, 255, 255), RGB(255, 255, 255));
    GdiRoundFrame(s, a, 3, RGB(150, 172, 200));
    CHAR b[300];
    if (Fd.Folder[0]) {
        CHAR p[260];
        ShUtf16ToUtf8(p, sizeof(p), Fd.Folder, (ULONG)wcslen(Fd.Folder));
        _snprintf(b, sizeof(b), "%s", p);
    } else strcpy(b, "Computer");
    GdiDrawImage(s, Fd.Folder[0] ? ShIcons.Folder16 : ShIcons.Pc16, a.left + 5, a.top + 4, 255);
    FontDrawFit(s, Apxw.FontUi, a.left + 26, a.top + 17, b, RGB(20, 30, 44), a.right - a.left - 32);

    /* list */
    RECT l = FdListRect(c);
    GdiFillRect(s, l, RGB(255, 255, 255));
    GdiRoundFrame(s, InflateRectR(l, 1), 1, RGB(171, 173, 179));
    GdiGradientRect(s, MakeRect(l.left, l.top, l.right - l.left, 22), RGB(255, 255, 255), RGB(242, 245, 249));
    GdiFillRect(s, MakeRect(l.left, l.top + 21, l.right - l.left, 1), RGB(222, 228, 236));
    LONG xDate = l.right - 240, xSize = l.right - 80;
    FontDraw(s, Apxw.FontUi, l.left + 30, l.top + 15, "Name", RGB(76, 96, 122));
    if (Fd.Folder[0]) {
        FontDraw(s, Apxw.FontUi, xDate, l.top + 15, "Date modified", RGB(76, 96, 122));
        FontDraw(s, Apxw.FontUi, xSize, l.top + 15, "Size", RGB(76, 96, 122));
    }
    RECT clip = s->Clip, lc;
    if (IntersectRect(&lc, &clip, &(RECT){ l.left, l.top + 22, l.right, l.bottom })) {
        GdiSetClip(s, &lc);
        if (!Fd.Count)
            FontDraw(s, Apxw.FontUi, l.left + 30, l.top + 46, Fd.Folder[0] ? "This folder is empty." : "No drives found.",
                     RGB(130, 140, 152));
        LONG rows = FdVisibleRows(c);
        for (LONG i = Fd.Scroll; i < (LONG)Fd.Count && i <= Fd.Scroll + rows; i++) {
            FD_ENTRY *e = &Fd.Entries[i];
            RECT r = MakeRect(l.left + 2, l.top + 23 + (i - Fd.Scroll) * FD_ROW, l.right - l.left - 12, FD_ROW);
            ShDrawSelection(s, r, i == Fd.Selected, w->Hot == FD_EL_ROW + i);
            PAPXIMAGE icon = e->Drive ? (e->Cd ? ShIcons.Cd16 : ShIcons.Hdd16) : e->Dir ? ShIcons.Folder16
                           : ShIsTextFileName(e->Name) ? ShIcons.Txt16 : ShIsPictureFileName(e->Name) ? ShIcons.Picture16
                           : ShIsAudioFileName(e->Name) ? ShIcons.Media16 : ShIcons.Doc16;
            GdiDrawImage(s, icon, r.left + 6, r.top + 3, 255);
            FontDrawFit(s, Apxw.FontUi, r.left + 28, r.top + 16, e->Utf8, RGB(16, 24, 34),
                        (Fd.Folder[0] ? xDate : r.right) - r.left - 38);
            if (!e->Drive) {
                ShFormatTime(b, sizeof(b), e->Mtime);
                FontDraw(s, Apxw.FontUi, xDate, r.top + 16, b, RGB(110, 120, 132));
                if (!e->Dir) {
                    ShFormatSize(b, sizeof(b), e->Size);
                    FontDraw(s, Apxw.FontUi, xSize, r.top + 16, b, RGB(110, 120, 132));
                }
            }
        }
        if ((LONG)Fd.Count > rows && rows > 0) {
            LONG trackH = l.bottom - l.top - 26;
            LONG thumbH = MAX(24, trackH * rows / (LONG)Fd.Count);
            LONG thumbY = l.top + 24 + (trackH - thumbH) * Fd.Scroll / MAX(1, (LONG)Fd.Count - rows);
            GdiRoundRect(s, MakeRect(l.right - 7, thumbY, 5, thumbH), 2, RGB(190, 200, 214), RGB(170, 182, 198));
        }
        GdiSetClip(s, &clip);
    }

    /* name + buttons */
    RECT ed = FdEditRect(c);
    FontDraw(s, Apxw.FontUi, c.left + 12, ed.top + 18, Fd.FolderMode ? "Folder:" : "File name:", RGB(20, 20, 20));
    ShEditPaint(s, ed, &Fd.Name, ShIsActive(w), CaretOn);
    FontDraw(s, Apxw.FontSmall, ed.left, ed.bottom + 14, Fd.Hint[0] ? Fd.Hint : Fd.FolderMode ? "Open the folder you want, then click Select Folder" : "All files", RGB(120, 130, 142));
    ShDrawButton(s, FdButtonRect(c, FD_EL_OK), Fd.FolderMode ? "Select" : Fd.Save ? "Save" : "Open", TRUE, w->Pressed == FD_EL_OK);
    ShDrawButton(s, FdButtonRect(c, FD_EL_CANCEL), "Cancel", w->Hot == FD_EL_CANCEL, w->Pressed == FD_EL_CANCEL);
}

static int FdHitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    RECT r = FdUpRect(c);
    if (PtInRect(&r, x, y)) return FD_EL_UP;
    r = FdButtonRect(c, FD_EL_OK);
    if (PtInRect(&r, x, y)) return FD_EL_OK;
    r = FdButtonRect(c, FD_EL_CANCEL);
    if (PtInRect(&r, x, y)) return FD_EL_CANCEL;
    r = FdEditRect(c);
    if (PtInRect(&r, x, y)) return FD_EL_EDIT;
    RECT l = FdListRect(c);
    if (PtInRect(&l, x, y)) {
        if (y >= l.top + 23) {
            LONG i = Fd.Scroll + (y - l.top - 23) / FD_ROW;
            if (i >= 0 && i < (LONG)Fd.Count) return FD_EL_ROW + (int)i;
        }
        return FD_EL_LIST;
    }
    return 0;
}

static VOID FdSelect(LONG i)
{
    Fd.Selected = i;
    if (i >= 0 && !Fd.Entries[i].Dir) ShEditSet(&Fd.Name, Fd.Entries[i].Utf8, TRUE);
    RECT c = ShClientRect(&FileDlgWindow);
    LONG rows = FdVisibleRows(c);
    if (i >= 0 && i < Fd.Scroll) Fd.Scroll = i;
    if (i >= Fd.Scroll + rows) Fd.Scroll = i - rows + 1;
}

static VOID FdOpenEntry(LONG i)
{
    FD_ENTRY *e = &Fd.Entries[i];
    if (e->Drive) FdNavigate(e->Name);
    else if (e->Dir) { WCHAR p[260]; JoinW(p, 260, Fd.Folder, e->Name); FdNavigate(p); }
    else { ShEditSet(&Fd.Name, e->Utf8, FALSE); FdAccept(); }
}

static VOID FdClick(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(y);
    if (id == FD_EL_UP) FdUp();
    else if (id == FD_EL_OK) FdAccept();
    else if (id == FD_EL_CANCEL) { FdFinish(NULL); return; }
    else if (id == FD_EL_EDIT) ShEditClick(&Fd.Name, FdEditRect(ShClientRect(w)), x);
    else if (id == FD_EL_LIST) Fd.Selected = -1;
    else if (id >= FD_EL_ROW) {
        LONG i = id - FD_EL_ROW;
        if (Dbl) { FdOpenEntry(i); return; }
        FdSelect(i);
    }
    if (FileDlgWindow.Open) ShInvalidateWindow(w);
}

static VOID FdKey(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Code == 0x01 && !k->E0) { FdFinish(NULL); return; }
    if (k->Code == 0x1C) {
        if (!Fd.Name.Len && Fd.Selected >= 0) FdOpenEntry(Fd.Selected);
        else FdAccept();
        return;
    }
    if (k->E0 && (k->Code == 0x48 || k->Code == 0x50)) {
        LONG i = Fd.Selected + (k->Code == 0x50 ? 1 : -1);
        if (i >= 0 && i < (LONG)Fd.Count) FdSelect(i);
        ShInvalidateWindow(w);
        return;
    }
    if (k->Code == 0x0E && !k->E0 && !Fd.Name.Len && k->Alt) { FdUp(); return; }   /* Alt+Backspace */
    if (ShEditKey(&Fd.Name, k)) { CaretOn = TRUE; LastBlink = ShTicks(); }
    ShInvalidateWindow(w);
}

static VOID FdWheel(PSHWINDOW w, LONG Delta)
{
    LONG rows = FdVisibleRows(ShClientRect(w));
    Fd.Scroll -= Delta / 40;
    Fd.Scroll = CLAMP(Fd.Scroll, 0, MAX(0, (LONG)Fd.Count - rows));
    ShInvalidateWindow(w);
}

static VOID FdTick(PSHWINDOW w) { if (!w->Minimized) BlinkTick(w, FdEditRect(ShClientRect(w))); }
static BOOLEAN FdQueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); FdFinish(NULL); return FALSE; }

VOID ShFileDialog(PSHWINDOW Owner, BOOLEAN Save, PCSTR Title, PCWSTR Folder, PCWSTR Name,
                  SH_FILEDLG_CALLBACK Callback, PVOID Context)
{
    ShFileDialogEx(Owner, Save, Title, Folder, Name, L".txt", Save ? "Saved as a text document (.txt is added when there's no extension)" : NULL,
                   Callback, Context);
}

VOID ShFileDialogEx(PSHWINDOW Owner, BOOLEAN Save, PCSTR Title, PCWSTR Folder, PCWSTR Name, PCWSTR DefaultExt, PCSTR Hint,
                    SH_FILEDLG_CALLBACK Callback, PVOID Context)
{
    if (FileDlgWindow.Open) FdFinish(NULL);
    Fd.FolderMode = FALSE;
    wcsncpy(Fd.DefExt, DefaultExt ? DefaultExt : L"", ARRAYSIZE(Fd.DefExt) - 1);
    strncpy(Fd.Hint, Hint ? Hint : "", sizeof(Fd.Hint) - 1);
    Fd.Save = Save;
    strncpy(Fd.Title, Title, sizeof(Fd.Title) - 1);
    Fd.Callback = Callback;
    Fd.Context = Context;
    if (Folder && Folder[0] && IsDirectory(Folder)) wcscpy(Fd.Folder, Folder);
    else if (Fd.LastFolder[0] && IsDirectory(Fd.LastFolder)) wcscpy(Fd.Folder, Fd.LastFolder);
    else if (IsDirectory(L"C:\\")) wcscpy(Fd.Folder, L"C:\\");
    else Fd.Folder[0] = 0;
    CHAR n[200] = "";
    if (Name) ShUtf16ToUtf8(n, sizeof(n), Name, (ULONG)wcslen(Name));
    ShEditSet(&Fd.Name, n, TRUE);
    FdLoad();
    FileDlgWindow.Title = Fd.Title;
    CenterOn(&FileDlgWindow, Owner, 620, 450);
    OpenModal(&FileDlgWindow, Owner);
}

/* a folder (Milestone 33): the callback gets the folder, or NULL when cancelled */
VOID ShFolderDialog(PSHWINDOW Owner, PCSTR Title, PCWSTR Folder, PCSTR Hint, SH_FILEDLG_CALLBACK Callback, PVOID Context)
{
    ShFileDialogEx(Owner, FALSE, Title, Folder, NULL, NULL, Hint, Callback, Context);
    Fd.FolderMode = TRUE;
    ShEditSet(&Fd.Name, "", FALSE);
    FdLoad();
    ShInvalidateWindow(&FileDlgWindow);
}

/* ================================================================ setup */
static VOID InitDialog(PSHWINDOW w)
{
    w->Dialog = TRUE;
    w->FixedSize = TRUE;
    w->MinW = 200;
    w->MinH = 100;
    w->Icon = NULL;
    ShRegisterWindow(w);
}

VOID ComDlgInitialize(VOID)
{
    Fd.Entries = ExAllocatePoolZero(NonPagedPool, sizeof(FD_ENTRY) * FD_MAX, 'glDF');

    PSHWINDOW w = &MsgBoxWindow;
    w->Paint = MbPaint; w->HitTest = MbHitTest; w->Click = MbClick; w->Key = MbKey; w->QueryClose = MbQueryClose;
    InitDialog(w);

    w = &InputWindow;
    w->Paint = InPaint; w->HitTest = InHitTest; w->Click = InClick; w->Key = InKey; w->Tick = InTick;
    w->QueryClose = InQueryClose;
    InitDialog(w);

    w = &FileDlgWindow;
    w->Paint = FdPaint; w->HitTest = FdHitTest; w->Click = FdClick; w->Key = FdKey; w->Wheel = FdWheel;
    w->Tick = FdTick; w->QueryClose = FdQueryClose;
    InitDialog(w);
    w->Icon = ShIcons.Folder16;
}
