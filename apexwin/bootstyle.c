/*
 * bootstyle.c - which boot screen and login screen ApexOS shows (Milestone 26).
 *
 *   Fluent        Windows 11's       (the default, like the Fluent theme)
 *   Metro Classic Windows 8's
 *   Metro 2015    Windows 10's
 *   Aero          Windows Vista / 7's
 *   Kid's Toy     after Windows XP's (our own toy-box look since Milestone 32)
 *   Classic       after Windows 2000's (Milestone 32)
 *   (login only)  Match the theme: the default since Milestone 32
 *
 * logon.ini keeps "Match the theme" as LoginScreen=M (Milestone 32: an older file's 5 meant it,
 * before Classic took that number - those files have no ScreenVersion= line).
 *
 * Both are the computer's settings, kept with the Login Box choice in C:\ApexOS\logon.ini.
 * The boot screen shows before any disk can be read, so its choice also goes into the boot
 * files: the \APEX\EDITION.INI boot module Setup writes in front of drive C: gets a
 * "BootScreen=" line (Setup writes that module 256 bytes long now; an older one is grown in
 * the boot table, which has room for it).
 */
#include "shell.h"

PCSTR const ShScreenStyleNames[SCREEN_STYLES] = {
    "Fluent - Windows 11 style", "Metro Classic - Windows 8 style", "Metro 2015 - Windows 10 style",
    "Aero - Windows Vista/7 style", "Kid's Toy - after Windows XP", "Classic - after Windows 2000",
};

static const WCHAR LogonIni[] = L"C:\\ApexOS\\logon.ini";

/* the three settings, read fresh each time (another account may have changed them) */
static VOID ReadIni(BOOLEAN *Box, ULONG *Boot, ULONG *Login)
{
    PCHAR d;
    ULONG n;
    *Box = FALSE; *Boot = SCREEN_FLUENT; *Login = SCREEN_MATCH;
    if (!NT_SUCCESS(IoReadWholeFile(LogonIni, (PVOID *)&d, &n))) return;
    BOOLEAN v2 = FALSE;
    CHAR login = 'M';
    for (ULONG i = 0; i < n; i++) {
        if (i && d[i - 1] != '\n') continue;
        if (i + 9 <= n && !_strnicmp(d + i, "Style=Box", 9)) *Box = TRUE;
        if (i + 12 <= n && !_strnicmp(d + i, "BootScreen=", 11) && d[i + 11] >= '0' && d[i + 11] < '0' + SCREEN_STYLES) *Boot = (ULONG)(d[i + 11] - '0');
        if (i + 13 <= n && !_strnicmp(d + i, "LoginScreen=", 12)) login = d[i + 12];
        if (i + 15 <= n && !_strnicmp(d + i, "ScreenVersion=", 14)) v2 = TRUE;
    }
    if (login >= '0' && login < '0' + SCREEN_STYLES && (v2 || login < '5')) *Login = (ULONG)(login - '0');
    ExFreePool(d);
}

static NTSTATUS WriteIni(BOOLEAN Box, ULONG Boot, ULONG Login)
{
    HANDLE h;
    if (NT_SUCCESS(ZwCreateFile(&h, L"C:\\ApexOS", FILE_OPEN_IF, FILE_DIRECTORY_FILE, 0, NULL))) ZwClose(h);
    CHAR t[256];
    ULONG n = (ULONG)_snprintf(t, sizeof(t),
                               "; how ApexOS starts and asks you to log on (Personalize, and Control Panel's Login Screen)\r\n"
                               "[Logon]\r\nStyle=%s\r\nBootScreen=%u\r\nLoginScreen=%c\r\nScreenVersion=2\r\n", Box ? "Box" : "Welcome", Boot,
                               Login >= SCREEN_STYLES ? 'M' : (CHAR)('0' + Login));
    return IoWriteWholeFile(LogonIni, t, n);
}

/* ApexOS Server always asks with the Login Box, like Windows Server, and has its own boot screen */
BOOLEAN ShLogonBoxStyle(VOID)
{
    if (ShEffectiveEdition() == ED_SERVER) return TRUE;
    BOOLEAN b; ULONG x, y; ReadIni(&b, &x, &y); return b;
}
ULONG ShBootScreenStyle(VOID) { BOOLEAN b; ULONG x, y; ReadIni(&b, &x, &y); return x; }
ULONG ShLoginScreenChoice(VOID) { BOOLEAN b; ULONG x, y; ReadIni(&b, &x, &y); return y; }
/* "Match the theme": the look of the theme last used on this computer */
ULONG ShLoginScreenStyle(VOID)
{
    ULONG y = ShLoginScreenChoice();
    if (y != SCREEN_MATCH) return y;
    switch (ShStyle) {
    case STYLE_FLUENT: return SCREEN_FLUENT;
    case STYLE_METRO: return ShLook == LOOK_METRO10 ? SCREEN_METRO10 : SCREEN_METRO8;
    case STYLE_LUNA: return SCREEN_XP;
    case STYLE_CLASSIC: return SCREEN_CLASSIC;
    default: return SCREEN_AERO;
    }
}

NTSTATUS ShSetLogonBoxStyle(BOOLEAN Box) { BOOLEAN b; ULONG x, y; ReadIni(&b, &x, &y); return WriteIni(Box, x, y); }
NTSTATUS ShSetLoginScreenStyle(ULONG Style) { if (ShEffectiveEdition() == ED_SERVER) return STATUS_NOT_SUPPORTED; BOOLEAN b; ULONG x, y; ReadIni(&b, &x, &y); return WriteIni(b, x, MIN(Style, (ULONG)SCREEN_MATCH)); }

/* ------------------------------------------------------------ the boot files */
#define LDR_LBA         1           /* as Setup lays them out (setup.c) */
#define LDR_MAX_SECTORS 62
#define EDITION_BYTES   256

static NTSTATUS WriteBootModule(ULONG Style)
{
    PDEVICE_OBJECT dev;
    if (!NT_SUCCESS(IoGetDeviceObjectPointer(L"\\Device\\Harddisk0\\Partition0", &dev))) return STATUS_NO_SUCH_DEVICE;
    ULONG ldrBytes = LDR_MAX_SECTORS * 512;
    PUCHAR ldr = ExAllocatePoolWithTag(NonPagedPool, ldrBytes, 'tooB'), sec = ExAllocatePoolWithTag(NonPagedPool, 512, 'tooB');
    NTSTATUS st = STATUS_NOT_FOUND;
    if (!ldr || !sec) { st = STATUS_INSUFFICIENT_RESOURCES; goto out; }
    st = IoReadWriteDevice(dev, FALSE, (ULONGLONG)LDR_LBA * 512, ldr, ldrBytes);
    if (!NT_SUCCESS(st)) goto out;
    st = STATUS_NOT_FOUND;
    /* the boot table: 'APXBOOTTABLE', entries of 48 bytes from +24: LBA, size, name */
    PUCHAR tbl = NULL;
    for (ULONG i = 0; i + 24 < ldrBytes; i++) if (!memcmp(ldr + i, "APXBOOTTABLE", 12)) { tbl = ldr + i; break; }
    if (!tbl) goto out;
    ULONG count = *(PULONG)(tbl + 12);
    PUCHAR e = NULL;
    for (ULONG i = 0; i < count && (ULONG)(tbl - ldr) + 24 + (i + 1) * 48 <= ldrBytes; i++)
        if (!_stricmp((PCHAR)tbl + 24 + i * 48 + 8, "\\APEX\\EDITION.INI")) e = tbl + 24 + i * 48;
    if (!e) goto out;                                  /* not an ApexOS boot manager on disk 0 (the live disc, say) */
    ULONG lba = *(PULONG)e, size = *(PULONG)(e + 4);
    st = IoReadWriteDevice(dev, FALSE, (ULONGLONG)lba * 512, sec, 512);
    if (!NT_SUCCESS(st)) goto out;
    /* keep its Edition= line, write the BootScreen= line */
    CHAR edition[48] = "";
    for (ULONG i = 0; i + 8 < MIN(size, 512u); i++) {
        if ((i && sec[i - 1] != '\n') || _strnicmp((PCHAR)sec + i, "Edition=", 8)) continue;
        ULONG k = 0;
        for (ULONG j = i + 8; j < MIN(size, 512u) && sec[j] != '\r' && sec[j] != '\n' && k + 1 < sizeof(edition); j++) edition[k++] = (CHAR)sec[j];
        edition[k] = 0;
    }
    memset(sec, ' ', 512);
    ULONG n = (ULONG)_snprintf((PCHAR)sec, 512, "Edition=%s\r\nBootScreen=%u\r\n", edition, Style);
    sec[n] = ' ';
    sec[EDITION_BYTES - 2] = '\r'; sec[EDITION_BYTES - 1] = '\n';
    st = IoReadWriteDevice(dev, TRUE, (ULONGLONG)lba * 512, sec, 512);
    if (NT_SUCCESS(st) && size != EDITION_BYTES) {     /* an older one: make its entry the new size */
        *(PULONG)(e + 4) = EDITION_BYTES;
        ULONG off = (ULONG)(e - ldr) & ~511u;
        st = IoReadWriteDevice(dev, TRUE, (ULONGLONG)LDR_LBA * 512 + off, ldr + off, 512);
    }
    CcPurgeDevice(dev);
    DbgPrint("Boot: boot screen %u written to the boot files (EDITION.INI at sector %u): %08x\n", Style, lba, st);
out:
    if (ldr) ExFreePool(ldr);
    if (sec) ExFreePool(sec);
    ObDereferenceObject(dev);
    return st;
}

/* STATUS_NOT_FOUND: saved, but this computer doesn't start from an installed ApexOS on disk 0 */
NTSTATUS ShSetBootScreenStyle(ULONG Style)
{
    if (ShEffectiveEdition() == ED_SERVER) return STATUS_NOT_SUPPORTED;
    BOOLEAN b;
    ULONG x, y;
    Style = MIN(Style, SCREEN_STYLES - 1u);
    ReadIni(&b, &x, &y);
    NTSTATUS st = WriteIni(b, Style, y);
    if (!NT_SUCCESS(st)) return st;
    return WriteBootModule(Style);
}
