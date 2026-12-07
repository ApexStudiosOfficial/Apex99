/*
 * setup.c - Apex Guest Additions Setup (SETUP.EXE on the Apex Guest Additions disc).
 *
 * Copies GUESTADD.EXE to C:\Program Files\Apex Guest Additions, registers it with ApexOS as a
 * program that starts with ApexOS (Programs and Features can remove it), and starts it at
 * once, so the clipboard, shared folders and drag and drop work without a restart. Run again
 * when it's installed, it offers to repair or remove it.
 */
#include "apexprog.h"

static SHWINDOW Win;
#define PRODUCT   "Apex Guest Additions"
#define VERSION   "1.0"
#define PUBLISHER "Apex Studios"
static const WCHAR Target[] = L"C:\\Program Files\\Apex Guest Additions";
static const SH_INSTALL_PROGRAM_EX Program = {
    "Apex Guest Additions", "guestadd.exe", "GUESTADD.EXE", "GUESTADD.AIM",
    "VirtualBox: display driver, shared clipboard, shared folders and drag and drop", NULL, "startup"
};

enum { PG_WELCOME, PG_COPY, PG_DONE, PG_FAILED, PG_MAINT, PG_REMOVED };
static int Page;
static WCHAR Source[260];              /* the disc's GA folder */
static PAPXIMAGE BigIcon;
static CHAR FailText[300];
static BOOLEAN InVirtualBox;
static ULONG Step;
static ULONG TotalKB;

enum { EL_NEXT = 1, EL_BACK, EL_REPAIR, EL_REMOVE };

static BOOLEAN Installed(VOID) { return ShProductInstalled(PRODUCT); }

static LONG Wrapped(PSURFACE s, PAPXFONT f, LONG x, LONG y, LONG MaxW, PCSTR Text, ULONG Color)
{
    CHAR line[256];
    PCSTR p = Text;
    while (*p) {
        ULONG n = 0, lastSpace = 0;
        PCSTR lastP = NULL;
        while (*p && *p != '\n' && n < sizeof(line) - 1) {
            line[n++] = *p;
            line[n] = 0;
            if (*p == ' ') { lastSpace = n - 1; lastP = p; }
            if (FontMeasure(f, line) > MaxW && lastP) { n = lastSpace; line[n] = 0; p = lastP; break; }
            p++;
        }
        line[n] = 0;
        FontDraw(s, f, x, y, line, Color);
        y += f->LineHeight + 2;
        if (*p == ' ' || *p == '\n') p++;
    }
    return y;
}

static RECT NextRect(RECT c) { return MakeRect(c.right - 112, c.bottom - 44, 96, 28); }
static RECT BackRect(RECT c) { return MakeRect(c.right - 216, c.bottom - 44, 96, 28); }
static RECT RepairRect(RECT c) { return MakeRect(c.left + 40, c.top + 150, c.right - c.left - 80, 54); }
static RECT RemoveRect(RECT c) { return MakeRect(c.left + 40, c.top + 212, c.right - c.left - 80, 54); }

static VOID Paint(PSHWINDOW w, PSURFACE s, RECT c)
{
    /* a band down the left, like the Apex Office and Apex Games setups */
    GdiGradientRect(s, MakeRect(c.left, c.top, 150, c.bottom - c.top - 60), RGB(30, 70, 140), RGB(20, 40, 90));
    GdiDrawImageScaled(s, BigIcon ? BigIcon : ShIcons.Pc, MakeRect(c.left + 43, c.top + 30, 64, 64), 255);
    FontDraw(s, Apxw.FontUiBold, c.left + 18, c.top + 124, "Apex Guest", RGB(255, 255, 255));
    FontDraw(s, Apxw.FontUiBold, c.left + 18, c.top + 142, "Additions", RGB(255, 255, 255));
    FontDraw(s, Apxw.FontSmall, c.left + 18, c.top + 162, "for VirtualBox", RGB(190, 210, 240));
    GdiFillRect(s, MakeRect(c.left, c.bottom - 60, c.right - c.left, 1), RGB(214, 220, 228));
    GdiFillRect(s, MakeRect(c.left, c.bottom - 59, c.right - c.left, 59), RGB(240, 242, 245));
    LONG x = c.left + 172, y = c.top + 40, mw = c.right - x - 24;
    ULONG ink = RGB(24, 32, 44), grey = RGB(96, 110, 126);
    switch (Page) {
    case PG_WELCOME:
        FontDraw(s, Apxw.FontUiBold, x, y, "Welcome to Apex Guest Additions Setup", ShColors.Heading);
        y = Wrapped(s, Apxw.FontUi, x, y + 28, mw,
                    "Apex Guest Additions make Apex99 work together with VirtualBox:\n\n"
                    "\xE2\x80\xA2 VirtualBox display driver: 3D, any resolution, following the window\n"
                    "\xE2\x80\xA2 Shared clipboard: copy and paste between your computer and ApexOS\n"
                    "\xE2\x80\xA2 Shared folders: folders on your computer as drives in Computer\n"
                    "\xE2\x80\xA2 Drag and drop: drag files from your computer onto the VM's window\n\n"
                    "Mouse integration is built into Apex99 and works without them.", ink);
        y += 12;
        if (InVirtualBox) Wrapped(s, Apxw.FontUi, x, y, mw, "This computer is a VirtualBox virtual machine. Click Install to continue.", RGB(30, 130, 60));
        else Wrapped(s, Apxw.FontUi, x, y, mw, "This computer doesn't look like a VirtualBox virtual machine, so the Guest Additions would have "
                     "nothing to do here. You can still install them, for when this disk runs in VirtualBox.", RGB(190, 100, 0));
        ShDrawButton(s, BackRect(c), "Cancel", w->Hot == EL_BACK, w->Pressed == EL_BACK);
        ShDrawButton(s, NextRect(c), "Install", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    case PG_COPY:
        FontDraw(s, Apxw.FontUiBold, x, y, "Installing...", ShColors.Heading);
        FontDraw(s, Apxw.FontUi, x, y + 30, "Copying Apex Guest Additions to C:\\Program Files.", grey);
        GdiRoundRect(s, MakeRect(x, y + 50, mw, 16), 3, RGB(230, 230, 230), RGB(248, 248, 248));
        GdiFillRect(s, MakeRect(x + 2, y + 52, (mw - 4) * (LONG)MIN(Step, 3u) / 3, 12), RGB(60, 160, 90));
        break;
    case PG_DONE:
        FontDraw(s, Apxw.FontUiBold, x, y, "Apex Guest Additions are installed", ShColors.Heading);
        Wrapped(s, Apxw.FontUi, x, y + 28, mw, InVirtualBox
                ? "They're running now, and start with Apex99 from now on. Restart Apex99 for the "
                  "VirtualBox display driver (until then, the Standard VGA driver draws the screen).\n\n"
                  "In VirtualBox, turn on what you'd like in the VM's settings: General > Advanced for the shared "
                  "clipboard and drag and drop, and Shared Folders (with Auto-mount) for folders. "
                  "Open Apex Guest Additions from the Start menu to see what's on."
                : "They'll start by themselves when Apex99 runs in VirtualBox.", ink);
        ShDrawButton(s, NextRect(c), "Finish", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    case PG_FAILED:
        FontDraw(s, Apxw.FontUiBold, x, y, "Setup couldn't finish", RGB(190, 40, 40));
        Wrapped(s, Apxw.FontUi, x, y + 28, mw, FailText, ink);
        ShDrawButton(s, NextRect(c), "Close", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    case PG_MAINT: {
        FontDraw(s, Apxw.FontUiBold, x, y, "Apex Guest Additions are installed", ShColors.Heading);
        FontDraw(s, Apxw.FontUi, x, y + 28, "What would you like to do?", grey);
        RECT r = RepairRect(c);
        r.left = x;
        ShDrawSelection(s, r, FALSE, w->Hot == EL_REPAIR);
        FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 22, "Repair", ink);
        FontDraw(s, Apxw.FontSmall, r.left + 12, r.top + 40, "Copy the Guest Additions from this disc again.", grey);
        r = RemoveRect(c);
        r.left = x;
        ShDrawSelection(s, r, FALSE, w->Hot == EL_REMOVE);
        FontDraw(s, Apxw.FontUiBold, r.left + 12, r.top + 22, "Remove", ink);
        FontDraw(s, Apxw.FontSmall, r.left + 12, r.top + 40, "Take them off this computer. Restart Apex99 to finish.", grey);
        ShDrawButton(s, NextRect(c), "Cancel", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    }
    default:
        FontDraw(s, Apxw.FontUiBold, x, y, "Apex Guest Additions were removed", ShColors.Heading);
        Wrapped(s, Apxw.FontUi, x, y + 28, mw, "They stop when you restart Apex99. Shared folders stay as drives until then.", ink);
        ShDrawButton(s, NextRect(c), "Close", w->Hot == EL_NEXT, w->Pressed == EL_NEXT);
        break;
    }
}

static VOID Fail(PCSTR What, NTSTATUS St)
{
    CHAR why[96];
    ShStatusText(St, why, sizeof(why));
    _snprintf(FailText, sizeof(FailText), "%s\n\n%s\n\nYou can run Setup again.", What, why);
    Page = PG_FAILED;
    ShInvalidateWindow(&Win);
}

static NTSTATUS CopyOne(PCWSTR Name, BOOLEAN Optional)
{
    WCHAR from[300], to[300];
    ShJoinPath(from, ARRAYSIZE(from), Source, Name);
    ShJoinPath(to, ARRAYSIZE(to), Target, Name);
    PVOID data;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(from, &data, &size);
    if (NT_SUCCESS(st)) {
        st = IoWriteWholeFile(to, data, size);
        ExFreePool(data);
        TotalKB += (size + 1023) / 1024;
    }
    return Optional ? STATUS_SUCCESS : st;
}

/* a step per tick, so the progress shows */
static VOID InstallStep(VOID)
{
    NTSTATUS st = STATUS_SUCCESS;
    switch (Step) {
    case 0: {
        if (IoQueryDriveKind('C') != DRIVE_KIND_FIXED) { Fail("Apex Guest Additions install on drive C:, and this computer doesn't have one. Install Apex99 on the hard disk first.", STATUS_OBJECT_PATH_NOT_FOUND); return; }
        HANDLE h;
        if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\Program Files", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
        st = ZwCreateFile(&h, Target, FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL);
        if (NT_SUCCESS(st)) ZwClose(h);
        else { Fail("The folder in C:\\Program Files couldn't be made.", st); return; }
        TotalKB = 0;
        break;
    }
    case 1:
        st = CopyOne(L"GUESTADD.EXE", FALSE);
        if (!NT_SUCCESS(st)) { Fail("GUESTADD.EXE couldn't be copied.", st); return; }
        CopyOne(L"GUESTADD.AIM", TRUE);
        CopyOne(L"GUESTA16.AIM", TRUE);
        break;
    case 2: {
        st = ShInstallProductEx(PRODUCT, PUBLISHER, VERSION, Target, MAX(TotalKB, 1u), &Program, 1);
        if (!NT_SUCCESS(st)) { Fail("Apex Guest Additions couldn't be registered with Apex99.", st); return; }
        DbgPrint("GA Setup: installed (%u KB)\n", TotalKB);
        break;
    }
    default: {
        /* start the services now (if they're already running, this does nothing) */
        WCHAR exe[300];
        ShJoinPath(exe, ARRAYSIZE(exe), Target, L"GUESTADD.EXE");
        ShRunProgramFile(exe, L"/startup", FALSE);
        Page = PG_DONE;
        ShInvalidateWindow(&Win);
        return;
    }
    }
    Step++;
    ShInvalidateWindow(&Win);
}

static VOID ElevatedFor(PVOID Ctx, BOOLEAN Allowed)
{
    if (!Allowed) return;
    if ((int)(ULONG_PTR)Ctx == EL_REMOVE) {
        NTSTATUS st = ShUninstallProduct(PRODUCT);
        if (!NT_SUCCESS(st)) { Fail("Apex Guest Additions couldn't be removed completely.", st); return; }
        DbgPrint("GA Setup: removed\n");
        Page = PG_REMOVED;
    } else { Step = 0; Page = PG_COPY; }
    ShInvalidateWindow(&Win);
}

static VOID AsAdmin(int What)
{
    if (ShIsAdmin()) ElevatedFor((PVOID)(ULONG_PTR)What, TRUE);
    else ShElevate("Apex Guest Additions Setup", BigIcon ? BigIcon : ShIcons.Setup, ElevatedFor, (PVOID)(ULONG_PTR)What);
}

static VOID RemoveAnswer(PVOID Ctx, int Button) { UNREFERENCED_PARAMETER(Ctx); if (Button == 0) AsAdmin(EL_REMOVE); }

static int HitTest(PSHWINDOW w, LONG x, LONG y, RECT c)
{
    UNREFERENCED_PARAMETER(w);
    if (Page == PG_COPY) return 0;
    RECT n = NextRect(c), b = BackRect(c);
    if (PtInRect(&n, x, y)) return EL_NEXT;
    if (Page == PG_WELCOME && PtInRect(&b, x, y)) return EL_BACK;
    if (Page == PG_MAINT) {
        RECT a = RepairRect(c), d = RemoveRect(c);
        a.left = d.left = c.left + 172;
        if (PtInRect(&a, x, y)) return EL_REPAIR;
        if (PtInRect(&d, x, y)) return EL_REMOVE;
    }
    return 0;
}

static VOID Click(PSHWINDOW w, int id, LONG x, LONG y, BOOLEAN Dbl)
{
    UNREFERENCED_PARAMETER(x); UNREFERENCED_PARAMETER(y); UNREFERENCED_PARAMETER(Dbl);
    switch (id) {
    case EL_BACK: ShCloseWindow(w); return;
    case EL_REPAIR: AsAdmin(EL_NEXT); break;
    case EL_REMOVE: {
        static PCSTR const b[2] = { "Remove", "Cancel" };
        ShMessageBox(w, "Apex Guest Additions Setup", "Remove Apex Guest Additions from this computer?\n\n"
                     "The shared clipboard, shared folders and drag and drop stop when Apex99 restarts.",
                     MB_ICON_QUESTION, b, 2, 1, 1, RemoveAnswer, NULL);
        return;
    }
    case EL_NEXT:
        if (Page == PG_WELCOME) AsAdmin(EL_NEXT);
        else { ShCloseWindow(w); return; }
        break;
    }
    ShInvalidateWindow(w);
}

static VOID Key(PSHWINDOW w, PKEY_EVENT k)
{
    if (k->Up) return;
    if (k->Ch == '\n' && Page != PG_COPY && Page != PG_MAINT) Click(w, EL_NEXT, 0, 0, FALSE);
    else if (k->Code == 0x01 && Page != PG_COPY) ShCloseWindow(w);
}

static VOID Tick(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); if (Page == PG_COPY) { InstallStep(); ShWantFrames(); } }
static BOOLEAN QueryClose(PSHWINDOW w) { UNREFERENCED_PARAMETER(w); return Page != PG_COPY; }

NTSTATUS ProgramMain(PAPEX_PROGRAM_ARGS Args)
{
    /* this Setup's own files: GA (Setup-x86.exe) or GA64 (Setup-x86-64.exe) */
#ifdef __x86_64__
    ShJoinPath(Source, ARRAYSIZE(Source), Args->Folder, L"GA64");
#else
    ShJoinPath(Source, ARRAYSIZE(Source), Args->Folder, L"GA");
#endif
    if (Args->FirstRun) {
        WCHAR ip[260];
        ShJoinPath(ip, ARRAYSIZE(ip), Source, L"GUESTADD.AIM");
        BigIcon = ShLoadImageFile(ip);
        ShJoinPath(ip, ARRAYSIZE(ip), Source, L"GUESTA16.AIM");
        PAPXIMAGE small = ShLoadImageFile(ip);
        Win.Title = "Apex Guest Additions Setup";
        Win.Icon = small ? small : ShIcons.Setup;
        RECT wa = ShWorkArea();
        Win.Rect = MakeRect(wa.left + (wa.right - wa.left - 620) / 2, wa.top + (wa.bottom - wa.top - 450) / 2, 640, 450);
        Win.FixedSize = TRUE;
        Win.Paint = Paint;
        Win.HitTest = HitTest;
        Win.Click = Click;
        Win.Key = Key;
        Win.Tick = Tick;
        Win.QueryClose = QueryClose;
        ShRegisterWindow(&Win);
    }
    InVirtualBox = VBoxHgcmAvailable();
    if (!Win.Open) Page = Installed() ? PG_MAINT : PG_WELCOME;
    ShOpenWindow(&Win);
    ShBringToFront(&Win);
    return STATUS_SUCCESS;
}
