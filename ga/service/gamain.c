/*
 * gamain.c - GUESTADD.EXE: starts the Guest Additions' services, and shows what they're doing.
 *
 * ApexOS runs it at every start with the document "/startup" (it's installed as a startup
 * program): it starts the services and opens nothing. Started from the Start menu, it opens
 * a window with the state of each service and the shared folders.
 */
#include "ga.h"

static SHWINDOW Win;
static BOOLEAN GaRunning;
enum { EL_REMOUNT = 1, EL_CLOSE };

static RECT BtnRect(RECT c, int i) { return MakeRect(c.right - 16 - (2 - i) * 158 + 8, c.bottom - 42, 150, 28); }

static VOID Line(PSURFACE s, LONG x, LONG y, BOOLEAN On, PCSTR Name, PCSTR State)
{
    ShDrawStatusDot(s, x, y - 10, On ? RGB(46, 180, 90) : RGB(170, 176, 186));
    FontDraw(s, Apxw.FontUiBold, x + 18, y, Name, RGB(24, 32, 44));
    FontDraw(s, Apxw.FontUi, x + 190, y, State, RGB(96, 110, 126));
}

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    GdiGradientRect(s, MakeRect(c.left, c.top, c.right - c.left, 64), RGB(255, 255, 255), RGB(236, 244, 252));
    GdiFillRect(s, MakeRect(c.left, c.top + 63, c.right - c.left, 1), RGB(214, 226, 240));
    GdiDrawImageScaled(s, ShIcons.Pc, MakeRect(c.left + 16, c.top + 12, 40, 40), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 68, c.top + 30, "Apex Guest Additions", ShColors.Heading);
    FontDraw(s, Apxw.FontUi, c.left + 68, c.top + 49, GaRunning ? "Running: this computer is a VirtualBox virtual machine."
             : "Not running: this computer isn't a VirtualBox virtual machine.", RGB(96, 110, 126));
    LONG x = c.left + 22, y = c.top + 96;
    CHAR b[160];
    Line(s, x, y, GaRunning && ClipClient, "Shared clipboard", GaRunning && ClipClient ? "On: copy and paste with your computer" : "Off (turn it on in the VM's settings)");
    y += 26;
    _snprintf(b, sizeof(b), "%u folder%s", GaSharedFolders, GaSharedFolders == 1 ? "" : "s");
    Line(s, x, y, GaRunning && GaSharedFolders, "Shared folders", GaRunning ? b : "Off");
    y += 26;
    Line(s, x, y, GaRunning && DndClient, "Drag and drop", GaRunning && DndClient ? "On: drag files from your computer onto this window" : "Off (turn it on in the VM's settings)");
    y += 26;
    Line(s, x, y, VBoxHgcmAvailable(), "Mouse and display", "Built into Apex99: mouse integration and auto-resize");
    y += 34;
    if (GaSharedFolders) {
        FontDraw(s, Apxw.FontUiBold, x, y, "Shared folders", ShColors.Heading);
        y += 22;
        for (ULONG i = 0; i < GaSharedFolders && i < GA_MAX_SHARES && y < c.bottom - 56; i++) {
            CHAR n[80];
            ShUtf16ToUtf8(n, sizeof(n), GaShares[i].Name, (ULONG)wcslen(GaShares[i].Name));
            _snprintf(b, sizeof(b), "%c:   %s (\\\\vboxsvr)", (CHAR)GaShares[i].Letter, n);
            GdiDrawImage(s, ShIcons.Network16, x, y - 13, 255);
            FontDraw(s, Apxw.FontUi, x + 22, y, b, RGB(24, 32, 44));
            y += 20;
        }
    }
    ShDrawButton(s, BtnRect(c, 0), "Find Shared Folders", w->Hot == EL_REMOUNT, w->Pressed == EL_REMOUNT);
    ShDrawButton(s, BtnRect(c, 1), "Close", w->Hot == EL_CLOSE, w->Pressed == EL_CLOSE);
}

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    for (int i = 0; i < 2; i++) { RECT r = BtnRect(c, i); if (PtInRect(&r, x, y)) return EL_REMOUNT + i; }
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    if (id == EL_CLOSE) { ShCloseWindow(w); return; }
    if (id == EL_REMOUNT && GaRunning) {
        /* folders added in VirtualBox while ApexOS runs */
        ULONG before = GaSharedFolders;
        GaSharedFolders = VBoxSfMountAll();
        if (GaSharedFolders != before) ShFilesChanged();
    }
    ShInvalidateWindow(w);
}

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    if (Args->FirstRun) {
        GaRunning = GaStart();
        if (!GaRunning) DbgPrint("GuestAdditions: not a VirtualBox VM, nothing to do\n");
        Win.Title = "Apex Guest Additions";
        Win.Icon = ShIcons.Pc16;
        RECT wa = ShWorkArea();
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - 560) / 2, wa.top + (wa.bottom - wa.top - 400) / 2, 560, 400);
        Win.FixedSize = TRUE;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        ShRegisterWindow(&Win);
    }
    if (Args->Document && !_wcsicmp(Args->Document, L"/startup")) return STATUS_SUCCESS;   /* at boot: just the services */
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
