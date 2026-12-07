/*
 * core.h - what ApexOS Setup for Windows (SETUP-WINDOWS.EXE) and for Linux (Setup-Linux) share,
 * Milestone 32. Plain C with no library calls, so both programs can include it.
 *
 * Both do what Windows' own Setup does when started from a running Windows: put what's needed to
 * start Setup on this PC, make it the next thing the PC starts, and restart into it. Here that's
 *   - the disc image, compressed (ApexOS.isz), which the ApexOS boot manager loads into memory and
 *     starts like a disc,
 *   - the Secure Boot chain from the disc (shim, the signed boot manager, MokManager) and our key,
 * all in \EFI\ApexOS on the EFI system partition (or a FAT32 partition of its own), and a UEFI
 * boot entry "ApexOS Setup" set as BootNext, so it's used once.
 */
#ifndef HOSTSETUP_CORE_H
#define HOSTSETUP_CORE_H

#include "../boot/inc/apxlz.h"

typedef unsigned char      hs_u8;
typedef unsigned short     hs_u16;
typedef unsigned int       hs_u32;
typedef unsigned long long hs_u64;

/* ------------------------------------------------------------ the disc image */
typedef int (*HS_READ)(void *Ctx, hs_u64 Offset, void *Buf, hs_u32 Len);   /* 1 = read */

typedef struct {
    HS_READ Read;
    void *Ctx;
    hs_u64 Size;                 /* bytes, from the volume descriptor */
    hs_u32 RootLba, RootLen;
    char VolumeId[33];
    char Edition[40];            /* "Ultimate", or "" for the plain disc */
    int Bits;                    /* 32 or 64 */
} HS_IMAGE;

static int hs_memeq(const void *a, const void *b, hs_u32 n)
{
    const hs_u8 *p = a, *q = b;
    while (n--) if (*p++ != *q++) return 0;
    return 1;
}
static hs_u32 hs_rd32(const hs_u8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((hs_u32)p[3] << 24); }
static char hs_upper(char c) { return c >= 'a' && c <= 'z' ? c - 32 : c; }

enum { HS_OK = 0, HS_ERR_READ, HS_ERR_NOT_ISO, HS_ERR_NOT_APEXOS };

/* find a file in the image, ISO 9660 names (8.3, upper case, ";1"), path with / or \ */
static int hs_find(HS_IMAGE *Im, const char *Path, hs_u32 *Lba, hs_u32 *Size)
{
    hs_u32 dirLba = Im->RootLba, dirLen = Im->RootLen;
    static hs_u8 sec[2048];
    while (*Path == '/' || *Path == '\\') Path++;
    while (*Path) {
        char part[64];
        int n = 0;
        while (*Path && *Path != '/' && *Path != '\\' && n < 63) part[n++] = hs_upper(*Path++);
        part[n] = 0;
        while (*Path == '/' || *Path == '\\') Path++;
        int found = 0;
        for (hs_u32 off = 0; off < dirLen && !found; off += 2048) {
            if (!Im->Read(Im->Ctx, (hs_u64)dirLba * 2048 + off, sec, 2048)) return 0;
            for (hs_u32 i = 0; i < 2048 && sec[i]; i += sec[i]) {
                hs_u8 *r = sec + i;
                int nl = r[32];
                char nm[64];
                int k = 0;
                for (; k < nl && k < 63 && r[33 + k] != ';'; k++) nm[k] = hs_upper((char)r[33 + k]);
                if (k && nm[k - 1] == '.') k--;
                nm[k] = 0;
                if (k == n && hs_memeq(nm, part, (hs_u32)n)) {
                    dirLba = hs_rd32(r + 2);
                    dirLen = hs_rd32(r + 10);
                    found = 1;
                    break;
                }
            }
        }
        if (!found) return 0;
    }
    *Lba = dirLba;
    *Size = dirLen;
    return 1;
}

static int hs_open(HS_IMAGE *Im)
{
    static hs_u8 vd[2048], cat[2048], ldr[64 * 1024];
    if (!Im->Read(Im->Ctx, 16 * 2048, vd, 2048)) return HS_ERR_READ;
    if (vd[0] != 1 || !hs_memeq(vd + 1, "CD001", 5)) return HS_ERR_NOT_ISO;
    Im->Size = (hs_u64)hs_rd32(vd + 80) * 2048;
    Im->RootLba = hs_rd32(vd + 156 + 2);
    Im->RootLen = hs_rd32(vd + 156 + 10);
    int n = 32;
    while (n && vd[40 + n - 1] == ' ') n--;
    for (int i = 0; i < n; i++) Im->VolumeId[i] = (char)vd[40 + i];
    Im->VolumeId[n] = 0;
    /* the El Torito boot image must be an ApexOS boot manager (its boot table) */
    if (!Im->Read(Im->Ctx, 17 * 2048, vd, 2048) || !hs_memeq(vd + 7, "EL TORITO", 9)) return HS_ERR_NOT_APEXOS;
    if (!Im->Read(Im->Ctx, (hs_u64)hs_rd32(vd + 71) * 2048, cat, 2048) || cat[0] != 1 || cat[32] != 0x88) return HS_ERR_NOT_APEXOS;
    hs_u32 count = cat[38] | (cat[39] << 8), rba = hs_rd32(cat + 40), len = count * 512;
    if (!len || len > sizeof(ldr) || !Im->Read(Im->Ctx, (hs_u64)rba * 2048, ldr, len)) return HS_ERR_NOT_APEXOS;
    int ok = 0;
    for (hs_u32 i = 0; i + 12 <= len && !ok; i += 4) ok = hs_memeq(ldr + i, "APXBOOTTABLE", 12);
    if (!ok) return HS_ERR_NOT_APEXOS;
    hs_u32 lba, size;
    if (!hs_find(Im, "EFI/BOOT/BOOTX64.EFI", &lba, &size)) return HS_ERR_NOT_APEXOS;   /* a UEFI disc */
    /* which edition and how many bits: \APEX\EDITION.INI on the edition discs, else the label */
    Im->Bits = 0;
    Im->Edition[0] = 0;
    if (hs_find(Im, "APEX/EDITION.INI", &lba, &size) && size < 2048 && Im->Read(Im->Ctx, (hs_u64)lba * 2048, vd, 2048)) {
        vd[size] = 0;
        char *t = (char *)vd;
        for (char *p = t; *p; p++) {
            if (hs_memeq(p, "Edition=", 8)) {
                int k = 0;
                for (p += 8; *p && *p != '\r' && *p != '\n' && k < 39; p++) Im->Edition[k++] = *p;
                Im->Edition[k] = 0;
                if (!*p) break;
            }
            if (hs_memeq(p, "Arch=x86-64", 11)) Im->Bits = 64;
            else if (hs_memeq(p, "Arch=x86", 8) && Im->Bits == 0) Im->Bits = 32;
        }
    }
    if (!Im->Bits) {
        int l = 0;
        while (Im->VolumeId[l]) l++;
        Im->Bits = l >= 3 && hs_memeq(Im->VolumeId + l - 3, "X64", 3) ? 64 : 32;
    }
    return HS_OK;
}

/* "ApexOS Ultimate (64-bit)" */
static void hs_describe(HS_IMAGE *Im, char *Out, int Max)
{
    const char *parts[4] = { "Apex99 ", Im->Edition, Im->Edition[0] ? " " : "", Im->Bits == 64 ? "(64-bit)" : "(32-bit)" };
    int o = 0;
    for (int i = 0; i < 4; i++)
        for (const char *p = parts[i]; *p && o < Max - 1; p++) Out[o++] = *p;
    Out[o] = 0;
}

/* a whole file from the image into Buf (Max bytes); returns its size, 0 if it isn't there */
static hs_u32 hs_read_file(HS_IMAGE *Im, const char *Path, void *Buf, hs_u32 Max)
{
    hs_u32 lba, size;
    if (!hs_find(Im, Path, &lba, &size) || size > Max) return 0;
    return Im->Read(Im->Ctx, (hs_u64)lba * 2048, Buf, size) ? size : 0;
}

/* the root directory's entry starting with Prefix (the key's 8.3 name is made up by mkiso) */
static int hs_find_prefix(HS_IMAGE *Im, const char *Prefix, char *Name, int Max)
{
    static hs_u8 sec[2048];
    int pl = 0;
    while (Prefix[pl]) pl++;
    for (hs_u32 off = 0; off < Im->RootLen; off += 2048) {
        if (!Im->Read(Im->Ctx, (hs_u64)Im->RootLba * 2048 + off, sec, 2048)) return 0;
        for (hs_u32 i = 0; i < 2048 && sec[i]; i += sec[i]) {
            hs_u8 *r = sec + i;
            int nl = r[32];
            if (nl < pl || !hs_memeq(r + 33, Prefix, (hs_u32)pl)) continue;
            int k = 0;
            for (; k < nl && k < Max - 1 && r[33 + k] != ';'; k++) Name[k] = (char)r[33 + k];
            Name[k] = 0;
            return 1;
        }
    }
    return 0;
}

/* the files that go in \EFI\ApexOS, from the disc */
typedef struct { const char *Disc; const char *Name; } HS_EFIFILE;
static const HS_EFIFILE hs_efi_files[] = {
    { "EFI/BOOT/BOOTX64.EFI", "shimx64.efi" },     /* shim, signed by Microsoft's UEFI CA */
    { "EFI/BOOT/GRUBX64.EFI", "grubx64.efi" },     /* the ApexOS boot manager, signed with our key */
    { "EFI/BOOT/MMX64.EFI",   "mmx64.efi" },       /* MokManager, to enrol our key once */
};
#define HS_KEY_NAME   "ENROLL_APEXOS_KEY.cer"
#define HS_IMAGE_NAME "ApexOS.isz"
#define HS_DIR        "EFI\\ApexOS"
#define HS_ENTRY_NAME "Apex99 Setup"
#define HS_LOADER     "\\EFI\\ApexOS\\shimx64.efi"

/* ------------------------------------------------------------ the UEFI boot entry */
typedef struct {
    hs_u32 Number;               /* partition number on its disk */
    hs_u64 StartLba, SizeLba;    /* in the disk's logical blocks */
    hs_u8 Signature[16];         /* the GPT partition GUID (as stored), or the MBR disk signature */
    int Gpt;
} HS_PARTITION;

/* EFI_LOAD_OPTION: attributes, path list length, description, then HD(...)/File(Path)/End.
   Returns its size (Out must hold 512 bytes). */
static hs_u32 hs_load_option(hs_u8 *Out, const HS_PARTITION *P, const char *Description, const char *Path)
{
    hs_u32 o = 0;
    Out[o++] = 1; Out[o++] = 0; Out[o++] = 0; Out[o++] = 0;          /* LOAD_OPTION_ACTIVE */
    hs_u32 lenAt = o;
    o += 2;
    for (const char *d = Description; *d; d++) { Out[o++] = (hs_u8)*d; Out[o++] = 0; }
    Out[o++] = 0; Out[o++] = 0;
    hs_u32 dp = o;
    /* HD(): media device path, hard drive */
    Out[o++] = 4; Out[o++] = 1; Out[o++] = 42; Out[o++] = 0;
    for (int i = 0; i < 4; i++) Out[o++] = (hs_u8)(P->Number >> (8 * i));
    for (int i = 0; i < 8; i++) Out[o++] = (hs_u8)(P->StartLba >> (8 * i));
    for (int i = 0; i < 8; i++) Out[o++] = (hs_u8)(P->SizeLba >> (8 * i));
    for (int i = 0; i < 16; i++) Out[o++] = P->Gpt ? P->Signature[i] : (i < 4 ? P->Signature[i] : 0);
    Out[o++] = P->Gpt ? 2 : 1;                                        /* partition format */
    Out[o++] = P->Gpt ? 2 : 1;                                        /* signature: GUID or MBR */
    /* File(): media device path, file path, UTF-16 with its NUL */
    hs_u32 n = 0;
    while (Path[n]) n++;
    hs_u32 fl = 4 + (n + 1) * 2;
    Out[o++] = 4; Out[o++] = 4; Out[o++] = (hs_u8)fl; Out[o++] = (hs_u8)(fl >> 8);
    for (hs_u32 i = 0; i <= n; i++) { Out[o++] = (hs_u8)Path[i]; Out[o++] = 0; }
    Out[o++] = 0x7F; Out[o++] = 0xFF; Out[o++] = 4; Out[o++] = 0;     /* end */
    hs_u32 pl = o - dp;
    Out[lenAt] = (hs_u8)pl; Out[lenAt + 1] = (hs_u8)(pl >> 8);
    return o;
}

/* is this load option ours? (by its description) */
static int hs_is_our_option(const hs_u8 *Opt, hs_u32 Size)
{
    const char *d = HS_ENTRY_NAME;
    hs_u32 o = 6;
    for (; *d; d++, o += 2) if (o + 1 >= Size || Opt[o] != (hs_u8)*d || Opt[o + 1]) return 0;
    return o + 1 < Size && !Opt[o] && !Opt[o + 1];
}

static const hs_u8 hs_esp_type[16] = {   /* C12A7328-F81F-11D2-BA4B-00A0C93EC93B, as stored */
    0x28, 0x73, 0x2A, 0xC1, 0x1F, 0xF8, 0xD2, 0x11, 0xBA, 0x4B, 0x00, 0xA0, 0xC9, 0x3E, 0xC9, 0x3B };

#endif
