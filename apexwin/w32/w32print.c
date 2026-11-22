/*
 * w32print.c - printing for Windows programs (Milestone 38): printer DCs and winspool.
 *
 * A printer DC (CreateDC with a printer's name, or the one PrintDlg returns) is a memory DC with a
 * white Letter-size page at 96 dots per inch, so programs' sizes come out as they expect; StartDoc,
 * StartPage, EndPage and EndDoc hand each finished page to ApexOS's spooler (apexwin/print.c), which
 * makes a PDF or sends it to a network printer. winspool answers the questions programs ask about
 * printers (EnumPrinters, GetDefaultPrinter, OpenPrinter, DocumentProperties...).
 */
#include "w32.h"

#define PAGE_W 816                       /* 8.5 x 11 inches at 96 dpi */
#define PAGE_H 1056
#define PAGE_DPI 96
#define ERROR_INVALID_PRINTER_NAME_ 1801
#define ERROR_UNKNOWN_PRINTER_DRIVER_ 1797
#ifndef ERROR_INVALID_LEVEL
#define ERROR_INVALID_LEVEL 124
#endif

HBITMAP WINAPI gdi32_CreateDIBSection(HDC hdc, const BITMAPINFO *bi, UINT Usage, PVOID *BitsOut, HANDLE Section, DWORD Offset);
HGDIOBJ WINAPI gdi32_SelectObject(HDC h, HGDIOBJ o);
BOOL WINAPI gdi32_DeleteObject(HGDIOBJ o);
HDC WINAPI gdi32_CreateCompatibleDC(HDC hdc);
BOOL WINAPI gdi32_DeleteDC(HDC h);
HGLOBAL WINAPI kernel32_GlobalAlloc(UINT Flags, SIZE_T Size);
LPVOID WINAPI kernel32_GlobalLock(HGLOBAL h);
BOOL WINAPI kernel32_GlobalUnlock(HGLOBAL h);

/* "Apex PDF Printer" (or "WINSPOOL" with a printer's name): its number, or -1 */
static LONG PrinterOf(LPCWSTR Driver, LPCWSTR Device)
{
    CHAR n[64];
    if (Device && *Device) {
        W32WtoA(n, sizeof(n), Device, -1);
        LONG i = PrnFind(n);
        if (i >= 0) return i;
    }
    if (Driver && !_wcsicmp(Driver, L"WINSPOOL")) return (LONG)PrnDefault();
    if (Driver && *Driver) { W32WtoA(n, sizeof(n), Driver, -1); return PrnFind(n); }
    return -1;
}

static VOID WhitePage(PGDI_DC dc)
{
    if (!dc->Bitmap || !dc->Bitmap->Bitmap.Bits) return;
    for (LONG y = 0; y < dc->Bitmap->Bitmap.Height; y++) {
        PULONG row = (PULONG)(dc->Bitmap->Bitmap.Bits + (SIZE_T)y * dc->Bitmap->Bitmap.Stride);
        for (LONG x = 0; x < dc->Bitmap->Bitmap.Width; x++) row[x] = 0xFFFFFF;
    }
}

HDC W32CreatePrinterDc(LPCWSTR Driver, LPCWSTR Device)
{
    if (Driver && !_wcsicmp(Driver, L"DISPLAY")) return NULL;
    LONG p = PrinterOf(Driver, Device);
    if (p < 0) return NULL;
    HDC h = gdi32_CreateCompatibleDC(NULL);
    PGDI_DC dc = GdiDc(h);
    if (!dc) return NULL;
    BITMAPINFO bi;
    memset(&bi, 0, sizeof(bi));
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = PAGE_W;
    bi.bmiHeader.biHeight = -PAGE_H;                       /* top-down */
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    PVOID bits;
    HBITMAP page = gdi32_CreateDIBSection(h, &bi, 0, &bits, NULL, 0);
    if (!page) { gdi32_DeleteDC(h); return NULL; }
    HGDIOBJ old = gdi32_SelectObject(h, page);
    dc = GdiDc(h);
    if (old) gdi32_DeleteObject(old);
    dc->DefBitmap = GdiObj(page);                        /* DeleteDC frees the page */
    dc->Printer = (ULONG)p + 1;
    WhitePage(dc);
    return h;
}

int W32PrinterCaps(PGDI_DC Dc, int Index)
{
    UNREFERENCED_PARAMETER(Dc);
    switch (Index) {
    case 0: return 0x300;
    case TECHNOLOGY: return 2;                            /* DT_RASPRINTER */
    case HORZSIZE: return 216;                            /* mm */
    case VERTSIZE: return 279;
    case HORZRES: case 110: return PAGE_W;                /* and PHYSICALWIDTH */
    case VERTRES: case 111: return PAGE_H;                /* PHYSICALHEIGHT */
    case 112: case 113: return 0;                         /* PHYSICALOFFSETX/Y */
    case LOGPIXELSX: case LOGPIXELSY: return PAGE_DPI;
    case BITSPIXEL: return 32;
    case PLANES: return 1;
    case NUMCOLORS: return -1;
    case RASTERCAPS: return 0x7E99;
    case 40: case 42: return 100;                         /* ASPECTX/Y */
    case 44: return 141;
    case 34: return 0x7807;                               /* TEXTCAPS */
    case 28: return 0xFF; case 30: return 0xFE; case 32: return 0xFF;
    case 36: return 1;
    case 108: return 24;
    case 114: case 115: return 0;                         /* SCALINGFACTORX/Y */
    }
    return 0;
}

VOID W32PrinterDcGone(PGDI_DC Dc)
{
    if (Dc->PrintJob) PrnEndJob(Dc->PrintJob, TRUE);      /* never finished: thrown away */
    Dc->PrintJob = 0;
}

/* ------------------------------------------------------------ StartDoc ... EndDoc */
typedef struct { int cbSize; LPCWSTR lpszDocName, lpszOutput, lpszDatatype; DWORD fwType; } DOCINFOW;
typedef struct { int cbSize; LPCSTR lpszDocName, lpszOutput, lpszDatatype; DWORD fwType; } DOCINFOA;

static int StartDoc(HDC h, PCSTR Name, LPCWSTR Output)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !dc->Printer) { W32SetLastError(ERROR_INVALID_HANDLE); return -1; }
    if (dc->PrintJob) PrnEndJob(dc->PrintJob, TRUE);
    WCHAR out[MAX_PATH];
    BOOLEAN file = Output && *Output && _wcsicmp(Output, L"FILE:") && dc->Printer == 1;   /* "print to file" on the PDF printer */
    if (file) W32FullPath(W32CurrentProcess(), Output, out, MAX_PATH);
    dc->PrintJob = PrnStartJob(dc->Printer - 1, Name && *Name ? Name : W32CurrentProcess()->Name, file ? out : NULL);
    dc->PageStarted = FALSE;
    if (!dc->PrintJob) { W32SetLastError(ERROR_NOT_ENOUGH_MEMORY); return -1; }
    W32LOG("W32: printing \"%s\" (job %x)\n", Name ? Name : "", dc->PrintJob);
    return (int)(dc->PrintJob & 0x7FFFFFFF);
}
int WINAPI gdi32_StartDocW(HDC h, const DOCINFOW *d)
{
    CHAR n[96] = "";
    if (d && d->lpszDocName) W32Utf8FromW(n, sizeof(n), d->lpszDocName);
    return StartDoc(h, n, d ? d->lpszOutput : NULL);
}
int WINAPI gdi32_StartDocA(HDC h, const DOCINFOA *d)
{
    WCHAR out[MAX_PATH];
    if (d && d->lpszOutput) W32AtoW(out, MAX_PATH, d->lpszOutput, -1);
    return StartDoc(h, d && d->lpszDocName ? d->lpszDocName : NULL, d && d->lpszOutput ? out : NULL);
}
int WINAPI gdi32_StartPage(HDC h)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !dc->Printer || !dc->PrintJob) return -1;
    WhitePage(dc);
    dc->PageStarted = TRUE;
    return 1;
}
int WINAPI gdi32_EndPage(HDC h)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !dc->Printer || !dc->PrintJob || !dc->Bitmap) return -1;
    GDI_BITMAP *b = &dc->Bitmap->Bitmap;
    PrnAddPage(dc->PrintJob, (const ULONG *)b->Bits, (ULONG)b->Width, (ULONG)b->Height, b->Stride / 4, PAGE_DPI);
    dc->PageStarted = FALSE;
    WhitePage(dc);
    return 1;
}
int WINAPI gdi32_EndDoc(HDC h)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !dc->Printer || !dc->PrintJob) return -1;
    if (dc->PageStarted) gdi32_EndPage(h);
    PrnEndJob(dc->PrintJob, FALSE);
    dc->PrintJob = 0;
    return 1;
}
int WINAPI gdi32_AbortDoc(HDC h)
{
    PGDI_DC dc = GdiDc(h);
    if (!dc || !dc->Printer) return -1;
    if (dc->PrintJob) PrnEndJob(dc->PrintJob, TRUE);
    dc->PrintJob = 0;
    return 1;
}
int WINAPI gdi32_SetAbortProc(HDC h, PVOID p) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(p); return 1; }
/* the old way: Escape(STARTDOC/NEWFRAME/ENDDOC) */
int WINAPI gdi32_Escape(HDC h, int e, int n, LPCSTR In, LPVOID Out)
{
    UNREFERENCED_PARAMETER(n); UNREFERENCED_PARAMETER(Out);
    switch (e) {
    case 8: return 1;                                     /* QUERYESCSUPPORT */
    case 10: { DOCINFOA d = { sizeof(d), In, NULL, NULL, 0 }; return gdi32_StartDocA(h, &d) > 0 ? 1 : -1; }   /* STARTDOC */
    case 1: return gdi32_EndPage(h) > 0 && gdi32_StartPage(h) > 0 ? 1 : -1;   /* NEWFRAME */
    case 11: return gdi32_EndDoc(h);                      /* ENDDOC */
    case 2: return gdi32_AbortDoc(h);                     /* ABORTDOC */
    case 9: return 1;                                     /* SETABORTPROC */
    }
    return 0;
}

/* ------------------------------------------------------------ DEVMODE / DEVNAMES */
/* a DEVMODEW (220 bytes) or DEVMODEA (156) for a printer: Letter, portrait, colour, one copy */
VOID W32FillPrinterDevMode(PUCHAR dm, BOOLEAN Unicode, PCSTR Name)
{
    ULONG nameBytes = Unicode ? 64 : 32;
    memset(dm, 0, Unicode ? 220 : 156);
    if (Unicode) W32AtoW((PWCHAR)dm, 32, Name, -1); else strncpy((PCHAR)dm, Name, 31);
    PUCHAR p = dm + nameBytes;
    *(WORD *)(p + 0) = 0x0401;
    *(WORD *)(p + 4) = (WORD)(Unicode ? 220 : 156);
    *(DWORD *)(p + 8) = 0x1 | 0x2 | 0x100 | 0x400 | 0x800 | 0x2000;   /* orientation, paper, copies, quality, colour, y resolution */
    *(SHORT *)(p + 12) = 1;                              /* portrait */
    *(SHORT *)(p + 14) = 1;                              /* DMPAPER_LETTER */
    *(SHORT *)(p + 20) = 100;                            /* scale */
    *(SHORT *)(p + 22) = 1;                              /* copies */
    *(SHORT *)(p + 26) = PAGE_DPI;                       /* print quality: dpi */
    *(SHORT *)(p + 28) = 2;                              /* DMCOLOR_COLOR */
    *(SHORT *)(p + 30) = 1;                              /* simplex */
    *(SHORT *)(p + 32) = PAGE_DPI;                       /* y resolution */
}

/* DEVNAMES: driver, device, port as offsets (in characters) from the start */
HGLOBAL W32PrinterDevNames(ULONG Printer, BOOLEAN Unicode)
{
    PRN_INFO in;
    if (!PrnGetInfo(Printer, &in)) return NULL;
    PCSTR parts[3] = { "winspool", in.Name, in.Pdf ? "PORTPROMPT:" : "IPP:" };
    ULONG cs = Unicode ? 2 : 1, off = 8 / cs, total = 8;
    for (int i = 0; i < 3; i++) total += ((ULONG)strlen(parts[i]) + 1) * cs;
    HGLOBAL g = kernel32_GlobalAlloc(0x42, total);
    PUCHAR d = g ? kernel32_GlobalLock(g) : NULL;
    if (!d) return g;
    for (int i = 0; i < 3; i++) {
        ((WORD *)d)[i] = (WORD)off;
        if (Unicode) W32AtoW((PWCHAR)d + off, 64, parts[i], -1); else strcpy((PCHAR)d + off, parts[i]);
        off += (ULONG)strlen(parts[i]) + 1;
    }
    ((WORD *)d)[3] = Printer == PrnDefault() ? 1 : 0;    /* DN_DEFAULTPRN */
    kernel32_GlobalUnlock(g);
    return g;
}

HGLOBAL W32PrinterDevMode(ULONG Printer, BOOLEAN Unicode)
{
    PRN_INFO in;
    if (!PrnGetInfo(Printer, &in)) return NULL;
    HGLOBAL g = kernel32_GlobalAlloc(0x42, 220);
    PUCHAR d = g ? kernel32_GlobalLock(g) : NULL;
    if (d) { W32FillPrinterDevMode(d, Unicode, in.Name); kernel32_GlobalUnlock(g); }
    return g;
}

HDC W32PrinterDcFor(ULONG Printer)
{
    PRN_INFO in;
    if (!PrnGetInfo(Printer, &in)) return NULL;
    WCHAR n[64];
    W32AtoW(n, 64, in.Name, -1);
    return W32CreatePrinterDc(L"WINSPOOL", n);
}

/* ------------------------------------------------------------ winspool */
#define PRINTER_ENUM_LOCAL 2
#define PRINTER_ATTRIBUTE_DEFAULT 4
#define PRINTER_ATTRIBUTE_NETWORK 0x10
#define PRINTER_ATTRIBUTE_LOCAL 0x40
#define PRN_MAGIC 0x50524E31

typedef struct { ULONG Magic; ULONG Printer; } PRN_HANDLE;

BOOL WINAPI winspool_GetDefaultPrinterW(LPWSTR Buf, LPDWORD Size)
{
    PRN_INFO in;
    if (!Size || !PrnGetInfo(PrnDefault(), &in)) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    DWORD need = (DWORD)strlen(in.Name) + 1;
    if (!Buf || *Size < need) { *Size = need; W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    W32AtoW(Buf, *Size, in.Name, -1);
    *Size = need;
    return TRUE;
}
BOOL WINAPI winspool_GetDefaultPrinterA(LPSTR Buf, LPDWORD Size)
{
    PRN_INFO in;
    if (!Size || !PrnGetInfo(PrnDefault(), &in)) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    DWORD need = (DWORD)strlen(in.Name) + 1;
    if (!Buf || *Size < need) { *Size = need; W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    strcpy(Buf, in.Name);
    *Size = need;
    return TRUE;
}
BOOL WINAPI winspool_SetDefaultPrinterW(LPCWSTR Name)
{
    CHAR n[64];
    W32WtoA(n, sizeof(n), Name ? Name : L"", -1);
    LONG i = PrnFind(n);
    if (i < 0) { W32SetLastError(ERROR_INVALID_PRINTER_NAME_); return FALSE; }
    return TRUE;                                          /* only the user changes it (Devices and Printers) */
}
BOOL WINAPI winspool_SetDefaultPrinterA(LPCSTR Name) { WCHAR w[64]; W32AtoW(w, 64, Name ? Name : "", -1); return winspool_SetDefaultPrinterW(w); }

/* levels 1, 2, 4 and 5: the structures, then their strings, in Buf */
static BOOL Enum(DWORD Level, LPBYTE Buf, DWORD Size, LPDWORD Needed, LPDWORD Returned, BOOLEAN Unicode)
{
    ULONG count = PrnCount(), ptr = sizeof(PVOID);
    ULONG fixed = Level == 1 ? 4 * ptr : Level == 2 ? 13 * ptr + 8 * 4 + ptr + ptr : Level == 4 ? 2 * ptr + 4 : Level == 5 ? 2 * ptr + 4 * 3 : 0;
    if (!fixed) { W32SetLastError(ERROR_INVALID_LEVEL); return FALSE; }
    if (Level == 2) fixed = ptr == 8 ? 136 : 84;
    ULONG cs = Unicode ? 2 : 1, need = fixed * count;
    PRN_INFO in;
    for (ULONG i = 0; i < count; i++) if (PrnGetInfo(i, &in)) need += ((ULONG)strlen(in.Name) + 1 + (ULONG)strlen(in.Uri) + 1 + 32) * cs;
    if (Needed) *Needed = need;
    if (Returned) *Returned = 0;
    if (!Buf || Size < need) { W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    memset(Buf, 0, need);
    PUCHAR strings = Buf + fixed * count;
    for (ULONG i = 0; i < count; i++) {
        if (!PrnGetInfo(i, &in)) continue;
        PVOID name = strings;
        if (Unicode) { W32AtoW((PWCHAR)strings, 64, in.Name, -1); strings += (strlen(in.Name) + 1) * 2; }
        else { strcpy((PCHAR)strings, in.Name); strings += strlen(in.Name) + 1; }
        PCSTR portA = in.Pdf ? "PORTPROMPT:" : in.Uri;
        PVOID port = strings;
        if (Unicode) { W32AtoW((PWCHAR)strings, 200, portA, -1); strings += (strlen(portA) + 1) * 2; }
        else { strcpy((PCHAR)strings, portA); strings += strlen(portA) + 1; }
        PVOID driver = strings;
        if (Unicode) { W32AtoW((PWCHAR)strings, 32, "ApexOS Printer", -1); strings += 30; }
        else { strcpy((PCHAR)strings, "ApexOS Printer"); strings += 15; }
        DWORD attr = (in.Pdf ? PRINTER_ATTRIBUTE_LOCAL : PRINTER_ATTRIBUTE_NETWORK) | (in.Default ? PRINTER_ATTRIBUTE_DEFAULT : 0);
        PUCHAR e = Buf + fixed * i;
        PVOID *pp = (PVOID *)e;
        if (Level == 1) { *(DWORD *)e = 0x00800000; pp[1] = name; pp[2] = name; pp[3] = NULL; }   /* flags, description, name, comment */
        else if (Level == 4) { pp[0] = name; pp[1] = NULL; *(DWORD *)(e + 2 * ptr) = attr; }
        else if (Level == 5) { pp[0] = name; pp[1] = port; *(DWORD *)(e + 2 * ptr) = attr; *(DWORD *)(e + 2 * ptr + 4) = 15000; *(DWORD *)(e + 2 * ptr + 8) = 45000; }
        else {                                            /* PRINTER_INFO_2 */
            pp[1] = name; pp[3] = port; pp[4] = driver;
            ULONG d = 13 * ptr;                           /* after the 13 pointers (server, name, share, port, driver, comment, location, devmode, sepfile, processor, datatype, params, security) */
            *(DWORD *)(e + d) = attr;
            *(DWORD *)(e + d + 4) = 1;                    /* priority */
            *(DWORD *)(e + d + 24) = 0;                   /* status */
        }
        if (Returned) (*Returned)++;
    }
    return TRUE;
}
BOOL WINAPI winspool_EnumPrintersW(DWORD Flags, LPWSTR Name, DWORD Level, LPBYTE Buf, DWORD Size, LPDWORD Needed, LPDWORD Returned)
{
    UNREFERENCED_PARAMETER(Flags); UNREFERENCED_PARAMETER(Name);
    return Enum(Level, Buf, Size, Needed, Returned, TRUE);
}
BOOL WINAPI winspool_EnumPrintersA(DWORD Flags, LPSTR Name, DWORD Level, LPBYTE Buf, DWORD Size, LPDWORD Needed, LPDWORD Returned)
{
    UNREFERENCED_PARAMETER(Flags); UNREFERENCED_PARAMETER(Name);
    return Enum(Level, Buf, Size, Needed, Returned, FALSE);
}

BOOL WINAPI winspool_OpenPrinterW(LPWSTR Name, HANDLE *Out, PVOID Defaults)
{
    UNREFERENCED_PARAMETER(Defaults);
    if (!Out) { W32SetLastError(ERROR_INVALID_PARAMETER); return FALSE; }
    LONG p = PrinterOf(NULL, Name);
    if (p < 0) { *Out = NULL; W32SetLastError(ERROR_INVALID_PRINTER_NAME_); return FALSE; }
    PRN_HANDLE *h = W32Alloc(sizeof(PRN_HANDLE));
    if (!h) return FALSE;
    h->Magic = PRN_MAGIC;
    h->Printer = (ULONG)p;
    *Out = h;
    return TRUE;
}
BOOL WINAPI winspool_OpenPrinterA(LPSTR Name, HANDLE *Out, PVOID Defaults)
{
    WCHAR w[64];
    W32AtoW(w, 64, Name ? Name : "", -1);
    return winspool_OpenPrinterW(Name ? w : NULL, Out, Defaults);
}
BOOL WINAPI winspool_OpenPrinter2W(LPWSTR Name, HANDLE *Out, PVOID Defaults, PVOID Options) { UNREFERENCED_PARAMETER(Options); return winspool_OpenPrinterW(Name, Out, Defaults); }
BOOL WINAPI winspool_ClosePrinter(HANDLE h)
{
    PRN_HANDLE *p = h;
    if (!p || p->Magic != PRN_MAGIC) { W32SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    p->Magic = 0;
    W32Free(p);
    return TRUE;
}

/* the size of a DEVMODE, or one filled in */
static LONG DocProps(HANDLE h, PCSTR Name, PVOID Out, DWORD Mode, BOOLEAN Unicode)
{
    PRN_HANDLE *p = h;
    PRN_INFO in;
    ULONG printer = p && p->Magic == PRN_MAGIC ? p->Printer : (ULONG)MAX(PrnFind(Name), 0);
    if (!PrnGetInfo(printer, &in)) return -1;
    if (!Mode) return Unicode ? 220 : 156;
    if ((Mode & 2) && Out) W32FillPrinterDevMode(Out, Unicode, in.Name);    /* DM_OUT_BUFFER */
    return 1;                                             /* IDOK */
}
LONG WINAPI winspool_DocumentPropertiesW(HWND w, HANDLE h, LPWSTR Name, PVOID Out, PVOID In, DWORD Mode)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(In);
    CHAR n[64] = "";
    if (Name) W32WtoA(n, sizeof(n), Name, -1);
    return DocProps(h, n, Out, Mode, TRUE);
}
LONG WINAPI winspool_DocumentPropertiesA(HWND w, HANDLE h, LPSTR Name, PVOID Out, PVOID In, DWORD Mode)
{
    UNREFERENCED_PARAMETER(w); UNREFERENCED_PARAMETER(In);
    return DocProps(h, Name ? Name : "", Out, Mode, FALSE);
}

BOOL WINAPI winspool_GetPrinterW(HANDLE h, DWORD Level, LPBYTE Buf, DWORD Size, LPDWORD Needed)
{
    PRN_HANDLE *p = h;
    if (!p || p->Magic != PRN_MAGIC) { W32SetLastError(ERROR_INVALID_HANDLE); return FALSE; }
    /* all of them, then the one asked for moved to the front */
    DWORD need = 0, got = 0;
    Enum(Level, NULL, 0, &need, &got, TRUE);
    PUCHAR all = W32Alloc(need ? need : 1);
    if (!all) return FALSE;
    BOOL ok = Enum(Level, all, need, &need, &got, TRUE);
    ULONG fixed = Level == 2 ? (sizeof(PVOID) == 8 ? 136 : 84) : Level == 1 ? 4 * sizeof(PVOID) : Level == 4 ? 2 * sizeof(PVOID) + 4 : 2 * sizeof(PVOID) + 12;
    if (Needed) *Needed = need;
    if (!ok || !Buf || Size < need) { W32Free(all); W32SetLastError(ERROR_INSUFFICIENT_BUFFER); return FALSE; }
    /* the strings are pointers into "all": move everything, then fix them up */
    memcpy(Buf, all, need);
    if (p->Printer) memcpy(Buf, all + fixed * p->Printer, fixed);
    LONG_PTR delta = Buf - all;
    PVOID *pp = (PVOID *)Buf;
    for (ULONG k = 0; k < fixed / sizeof(PVOID); k++)
        if (pp[k] >= (PVOID)all && pp[k] < (PVOID)(all + need)) pp[k] = (PUCHAR)pp[k] + delta;
    W32Free(all);
    return TRUE;
}

BOOL WINAPI winspool_GetPrinterDriverW(HANDLE h, LPWSTR Env, DWORD Level, LPBYTE Buf, DWORD Size, LPDWORD Needed)
{
    UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Env); UNREFERENCED_PARAMETER(Level); UNREFERENCED_PARAMETER(Buf); UNREFERENCED_PARAMETER(Size);
    if (Needed) *Needed = 0;
    W32SetLastError(ERROR_UNKNOWN_PRINTER_DRIVER_);
    return FALSE;
}
DWORD WINAPI winspool_DeviceCapabilitiesW(LPCWSTR Device, LPCWSTR Port, WORD Cap, LPWSTR Out, PVOID Dm)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Port); UNREFERENCED_PARAMETER(Dm);
    switch (Cap) {
    case 2:                                               /* DC_PAPERS */
        if (Out) *(WORD *)Out = 1;
        return 1;
    case 3:                                               /* DC_PAPERSIZE, tenths of a mm */
        if (Out) { ((LONG *)Out)[0] = 2159; ((LONG *)Out)[1] = 2794; }
        return 1;
    case 16:                                              /* DC_PAPERNAMES */
        if (Out) { memset(Out, 0, 128); wcscpy(Out, L"Letter"); }
        return 1;
    case 18:                                              /* DC_COPIES */
        return 1;
    case 32:                                              /* DC_COLORDEVICE */
        return 1;
    case 13:                                              /* DC_ENUMRESOLUTIONS */
        if (Out) { ((LONG *)Out)[0] = PAGE_DPI; ((LONG *)Out)[1] = PAGE_DPI; }
        return 1;
    }
    return 0;
}
DWORD WINAPI winspool_DeviceCapabilitiesA(LPCSTR Device, LPCSTR Port, WORD Cap, LPSTR Out, PVOID Dm)
{
    UNREFERENCED_PARAMETER(Device); UNREFERENCED_PARAMETER(Port);
    if (Cap == 16) { if (Out) { memset(Out, 0, 64); strcpy(Out, "Letter"); } return 1; }
    return winspool_DeviceCapabilitiesW(NULL, NULL, Cap, (LPWSTR)Out, Dm);
}

/* printing raw data straight to a printer (StartDocPrinter / WritePrinter): not here */
DWORD WINAPI winspool_StartDocPrinterW(HANDLE h, DWORD Level, LPBYTE Info) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Level); UNREFERENCED_PARAMETER(Info); W32SetLastError(ERROR_NOT_SUPPORTED); return 0; }
DWORD WINAPI winspool_StartDocPrinterA(HANDLE h, DWORD Level, LPBYTE Info) { return winspool_StartDocPrinterW(h, Level, Info); }
BOOL WINAPI winspool_WritePrinter(HANDLE h, LPVOID Buf, DWORD n, LPDWORD Written) { UNREFERENCED_PARAMETER(h); UNREFERENCED_PARAMETER(Buf); UNREFERENCED_PARAMETER(n); if (Written) *Written = 0; W32SetLastError(ERROR_NOT_SUPPORTED); return FALSE; }
BOOL WINAPI winspool_EndDocPrinter(HANDLE h) { UNREFERENCED_PARAMETER(h); return FALSE; }
BOOL WINAPI winspool_StartPagePrinter(HANDLE h) { UNREFERENCED_PARAMETER(h); return FALSE; }
BOOL WINAPI winspool_EndPagePrinter(HANDLE h) { UNREFERENCED_PARAMETER(h); return FALSE; }
