/*
 * efildr.c - the ApexOS Boot Manager for UEFI (Milestone 28; Secure Boot in Milestone 32)
 *
 * Built twice: GRUBX64.EFI for x86-64 firmware (started by shim, BOOTX64.EFI, so Secure Boot can
 * stay on; signed with ApexOS's key by tools/pesign.py) and BOOTIA32.EFI for 32-bit firmware.
 * It does on a UEFI PC what the 16-bit half of APXLDR does with the BIOS, then starts the 32-bit
 * half of APXLDR (efi_entry) as if the BIOS half had:
 *
 *   - finds where it was started from and the boot files there:
 *       the disc                      ISO 9660, APXLDR's boot table in CD sectors
 *       a USB drive in DD mode        the disc image on a 512-byte-sector drive: read all of it
 *                                     into memory too (\APEX\RAMCD.ISO), like the BIOS start
 *       a USB drive in ISO mode       Rufus's FAT32 copy of the disc: the boot files by name, and
 *                                     the drive's used part into memory (\APEX\RAMFAT.IMG)
 *       the hard disk                 the boot table Setup wrote (512-byte sectors on the disk)
 *       \EFI\ApexOS\ApexOS.isz        Setup started from Windows or Linux: the disc image,
 *                                     compressed (apxlz.h), unpacked into memory and started
 *   - offers "Press any key to boot from CD or DVD" when the disc starts on a PC where ApexOS
 *     is installed, and the F8 Advanced Boot Options menu
 *   - picks a GOP mode (EDITION.INI's Resolution=, else the screen's own size, else 1024x768)
 *   - leaves boot services with the memory map in E820 form, the boot files at 16 MB, the ACPI
 *     tables' address and the rest in the loader block (boot/inc/arc.h), and jumps to APXLDR.
 */
#include "efi.h"
#include "../inc/arc.h"
#include "../inc/apxlz.h"
#include "tramp.h"

#define MAX_FILES       16
#define FILES_PHYS      LOADER_FILEBUF_PHYS
#define MEM_LIMIT       (960ull << 20)          /* the boot files and RAM images: below this */
#define APXLDR_PHYS     0x7C00
#define TRAMP_PHYS      0x5000

/* shim checks this before it starts us (Secure Boot's revocation by generation) */
__attribute__((section(".sbat"), used)) static const char Sbat[] =
    "sbat,1,SBAT Version,sbat,1,https://github.com/rhboot/shim/blob/main/SBAT.md\n"
    "apexos,1,ApexOS,apexbootmgr,32,https://apexos.invalid/\n";

static EFI_SYSTEM_TABLE *St;
static EFI_BOOT_SERVICES *Bs;
static EFI_HANDLE Image;

static EFI_GUID LoadedImageGuid = { 0x5B1B31A1, 0x9562, 0x11d2, { 0x8E, 0x3F, 0x00, 0xA0, 0xC9, 0x69, 0x72, 0x3B } };
static EFI_GUID BlockIoGuid     = { 0x964e5b21, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID SfsGuid         = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID DevicePathGuid  = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID FileInfoGuid    = { 0x09576e92, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static EFI_GUID GopGuid         = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
static EFI_GUID EdidActiveGuid  = { 0xbd8c1056, 0x9f36, 0x44ec, { 0x92, 0xa8, 0xa6, 0x33, 0x7f, 0x81, 0x79, 0x86 } };
static EFI_GUID EdidFoundGuid   = { 0x1c0c34f6, 0xd380, 0x41fa, { 0xa0, 0x49, 0x8a, 0xd0, 0x6c, 0x1a, 0x66, 0xaa } };
static EFI_GUID Acpi20Guid      = { 0x8868e871, 0xe4f1, 0x11d3, { 0xbc, 0x22, 0x00, 0x80, 0xc7, 0x3c, 0x88, 0x81 } };
static EFI_GUID Acpi10Guid      = { 0xeb9d2d30, 0x2d88, 0x11d3, { 0x9a, 0x16, 0x00, 0x90, 0x27, 0x3f, 0xc1, 0x4d } };
static EFI_GUID GlobalVarGuid   = { 0x8BE4DF61, 0x93CA, 0x11d2, { 0xAA, 0x0D, 0x00, 0xE0, 0x98, 0x03, 0x2B, 0x8C } };

/* ------------------------------------------------------------ small helpers */
VOID *memset(VOID *d, int c, UINTN n) { UINT8 *p = d; while (n--) *p++ = (UINT8)c; return d; }
VOID *memcpy(VOID *d, const VOID *s, UINTN n) { UINT8 *p = d; const UINT8 *q = s; while (n--) *p++ = *q++; return d; }
VOID *memmove(VOID *d, const VOID *s, UINTN n)
{
    UINT8 *p = d; const UINT8 *q = s;
    if (p < q) while (n--) *p++ = *q++;
    else { p += n; q += n; while (n--) *--p = *--q; }
    return d;
}
int memcmp(const VOID *a, const VOID *b, UINTN n)
{
    const UINT8 *p = a, *q = b;
    for (; n; n--, p++, q++) if (*p != *q) return *p - *q;
    return 0;
}
static int GuidEq(EFI_GUID *a, EFI_GUID *b) { return !memcmp(a, b, sizeof(EFI_GUID)); }
static UINT32 Rd32(const UINT8 *p) { return p[0] | (p[1] << 8) | (p[2] << 16) | ((UINT32)p[3] << 24); }

static VOID Print(const CHAR16 *s) { St->ConOut->OutputString(St->ConOut, s); }
static VOID PrintA(const char *s)
{
    CHAR16 b[160];
    UINTN n = 0;
    while (*s) {
        if (*s == '\n') b[n++] = '\r';
        b[n++] = (UINT8)*s++;
        if (n > 150) { b[n] = 0; Print(b); n = 0; }
    }
    b[n] = 0;
    Print(b);
}
static VOID PrintHex(UINT64 v)
{
    char b[19] = "0x";
    for (int i = 0; i < 16; i++) b[2 + i] = "0123456789abcdef"[(v >> (60 - 4 * i)) & 15];
    b[18] = 0;
    PrintA(b);
}
static VOID PrintDec(UINT32 v)
{
    char b[24];
    int i = 23;
    b[i] = 0;
    do { b[--i] = (char)('0' + v % 10); v /= 10; } while (v);
    PrintA(b + i);
}

static VOID Fatal(const char *why)
{
    PrintA("\nApexOS cannot start: ");
    PrintA(why);
    PrintA("\n");
    for (;;) Bs->Stall(1000000);
}

static VOID *Pool(UINTN n)
{
    VOID *p = 0;
    if (Bs->AllocatePool(EfiLoaderData, n, &p) || !p) Fatal("not enough memory");
    return p;
}

/* pages below MEM_LIMIT; 0 when there aren't enough */
static UINT8 *LowPages(UINT64 Bytes)
{
    EFI_PHYSICAL_ADDRESS a = MEM_LIMIT - 1;
    if (Bs->AllocatePages(AllocateMaxAddress, EfiLoaderData, (UINTN)((Bytes + 4095) >> 12), &a)) return 0;
    return (UINT8 *)(UINTN)a;
}

static int KeyPressed(EFI_INPUT_KEY *k)
{
    return St->ConIn->ReadKeyStroke(St->ConIn, k) == EFI_SUCCESS;
}

/* ------------------------------------------------------------ reading */
typedef struct {
    EFI_BLOCK_IO *Bio;          /* raw blocks: the whole disc, drive or disk */
    UINT8 *Mem;                 /* or a disc image in memory (Setup's .isz) */
    UINT64 MemSize;
} MEDIA;

static int MediaRead(MEDIA *m, UINT64 Offset, VOID *Buf, UINTN Len)
{
    if (m->Mem) {
        if (Offset + Len > m->MemSize) return 0;
        memcpy(Buf, m->Mem + Offset, Len);
        return 1;
    }
    UINT32 bs = m->Bio->Media->BlockSize, shift = 0;
    while ((1u << shift) < bs) shift++;
    UINT8 *out = Buf;
    static UINT8 *bounce;
    if (!bounce) bounce = Pool(65536);
    while (Len) {
        UINT64 lba = Offset >> shift;
        UINTN in = (UINTN)(Offset & (bs - 1));
        UINTN chunk = 65536 - 65536 % bs;
        UINTN want = in + Len <= chunk ? (in + Len + bs - 1) / bs * bs : chunk;
        if (m->Bio->ReadBlocks(m->Bio, m->Bio->Media->MediaId, lba, want, bounce)) {
            /* a short last read at the end of the medium */
            want = bs;
            if (m->Bio->ReadBlocks(m->Bio, m->Bio->Media->MediaId, lba, want, bounce)) return 0;
        }
        UINTN n = want - in < Len ? want - in : Len;
        memcpy(out, bounce + in, n);
        out += n; Offset += n; Len -= n;
    }
    return 1;
}

/* ISO 9660: a file by path ("BOOT/APXLDR.BIN"), its byte offset and size */
static int IsoFind(MEDIA *m, const char *Path, UINT64 *Off, UINT32 *Size)
{
    UINT8 *s = Pool(2048);
    if (!MediaRead(m, 16 * 2048, s, 2048) || memcmp(s + 1, "CD001", 5)) return 0;
    UINT32 lba = Rd32(s + 156 + 2), len = Rd32(s + 156 + 10);
    while (*Path) {
        char comp[40];
        int n = 0;
        while (*Path && *Path != '/' && n < 38) comp[n++] = *Path++;
        comp[n] = 0;
        if (*Path == '/') Path++;
        int found = 0;
        for (UINT32 o = 0; o < len && !found; o += 2048) {
            if (!MediaRead(m, (UINT64)lba * 2048 + o, s, 2048)) return 0;
            for (UINT32 i = 0; i < 2048;) {
                UINT8 l = s[i];
                if (!l) break;
                UINT8 nl = s[i + 32];
                const char *nm = (const char *)s + i + 33;
                int k = 0;
                while (k < n && k < nl && (nm[k] == comp[k] || (comp[k] >= 'a' && comp[k] <= 'z' && nm[k] == comp[k] - 32))) k++;
                if (k == n && (nl == n || nm[n] == ';' || (nm[n] == '.' && nl > n && nm[n + 1] == ';'))) {
                    lba = Rd32(s + i + 2);
                    len = Rd32(s + i + 10);
                    found = 1;
                    break;
                }
                i += l;
            }
        }
        if (!found) return 0;
    }
    *Off = (UINT64)lba * 2048;
    *Size = len;
    return 1;
}

/* a file on a FAT (or any UEFI-readable) volume */
static UINT8 *FsLoad(EFI_FILE *Root, const CHAR16 *Path, UINT64 *Size, UINT8 *Into)
{
    EFI_FILE *f;
    if (Root->Open(Root, &f, Path, 1, 0)) return 0;
    UINT8 infob[512];
    UINTN isz = sizeof(infob);
    if (f->GetInfo(f, &FileInfoGuid, &isz, infob)) { f->Close(f); return 0; }
    UINT64 n = ((EFI_FILE_INFO *)infob)->FileSize;
    UINT8 *buf = Into ? Into : LowPages(n ? n : 1);
    if (!buf) { f->Close(f); return 0; }
    for (UINT64 at = 0; at < n;) {
        UINTN chunk = n - at > (1u << 24) ? (1u << 24) : (UINTN)(n - at);
        if (f->Read(f, &chunk, buf + at) || !chunk) { f->Close(f); return 0; }
        at += chunk;
    }
    f->Close(f);
    *Size = n;
    return buf;
}

static VOID AsciiToWide(CHAR16 *o, const char *s) { while (*s) *o++ = (UINT8)*s++; *o = 0; }

/* ------------------------------------------------------------ the boot table in APXLDR */
typedef struct {
    UINT8 Magic[12];
    UINT32 Count, Shift, ImageSectors;
    struct { UINT32 Lba, Size; char Name[40]; } Entry[MAX_FILES];
    UINT32 FatLba, FatBytes;
} BOOT_TABLE;

static UINT8 *Ldr;              /* APXLDR.BIN */
static UINT32 LdrSize, LdrEntry;
static BOOT_TABLE *Table;

static VOID ParseLoader(VOID)
{
    Table = 0;
    LdrEntry = 0;
    for (UINT32 i = 0; i + sizeof(BOOT_TABLE) <= LdrSize; i++) {
        if (!memcmp(Ldr + i, "APXEFIEN", 8)) LdrEntry = Rd32(Ldr + i + 8);
        if (!memcmp(Ldr + i, "APXBOOTTABLE", 12)) { Table = (BOOT_TABLE *)(Ldr + i); break; }
    }
    if (!Table) Fatal("the ApexOS boot files weren't found on this disc or disk.");
    if (!LdrEntry || LdrEntry < APXLDR_PHYS || LdrEntry >= APXLDR_PHYS + LdrSize) Fatal("this disc's boot manager is too old for UEFI.");
    if (!Table->Entry[0].Size) Fatal("the boot table is empty.");
}

/* ------------------------------------------------------------ the boot files */
typedef struct { char Name[40]; UINT8 *Data; UINT32 Size; } FILE_;
static FILE_ Files[MAX_FILES];
static UINT32 FileCount;
static UINT32 Media = 1;        /* the loader block's BootMedia: 1 disc (or its copy), 2 hard disk */
static const char *StartMsg = "Starting from the disc";

static VOID AddFile(const char *Name, UINT8 *Data, UINT32 Size)
{
    if (FileCount >= MAX_FILES) return;
    FILE_ *f = &Files[FileCount++];
    memset(f->Name, 0, 40);
    for (int i = 0; i < 39 && Name[i]; i++) f->Name[i] = Name[i];
    f->Data = Data;
    f->Size = Size;
}

/* the table's files from a medium: Unit is the sector size the table counts in */
static VOID LoadTableFiles(MEDIA *m, UINT32 Unit)
{
    for (int i = 0; i < MAX_FILES && Table->Entry[i].Size; i++) {
        UINT32 n = Table->Entry[i].Size;
        UINT8 *b = LowPages(n);
        if (!b) Fatal("not enough memory for the boot files");
        if (!MediaRead(m, (UINT64)Table->Entry[i].Lba * Unit, b, n)) Fatal("a disk read error occurred.");
        AddFile(Table->Entry[i].Name, b, n);
    }
}

/* the whole disc image, into memory as \APEX\RAMCD.ISO (a USB drive in DD mode) */
static VOID LoadDiscImage(MEDIA *m)
{
    UINT64 bytes = (UINT64)Table->ImageSectors * 2048;
    if (!bytes) {
        UINT8 s[2048];
        if (MediaRead(m, 16 * 2048, s, 2048)) bytes = (UINT64)Rd32(s + 80) * 2048;
    }
    UINT8 *b = bytes && bytes < MEM_LIMIT ? LowPages(bytes) : 0;
    if (!b) Fatal("not enough memory for the disc image");
    for (UINT64 at = 0; at < bytes; at += 1u << 22) {
        UINTN n = bytes - at > (1u << 22) ? (1u << 22) : (UINTN)(bytes - at);
        if (!MediaRead(m, at, b + at, n)) Fatal("a disk read error occurred.");
        if (!(at & ((1u << 26) - 1))) PrintA(".");
    }
    AddFile("\\APEX\\RAMCD.ISO", b, (UINT32)bytes);
}

/* the disc in memory (Setup's .isz/.iso): the table's files out of it, and it as RAMCD.ISO */
static VOID FromImage(UINT8 *Img, UINT64 Size)
{
    MEDIA m = { 0, Img, Size };
    UINT64 off;
    UINT32 sz;
    if (!IsoFind(&m, "BOOT/APXLDR.BIN", &off, &sz) || off + sz > Size) Fatal("That isn't an ApexOS disc image.");
    Ldr = Img + off;
    LdrSize = sz;
    ParseLoader();
    for (int i = 0; i < MAX_FILES && Table->Entry[i].Size; i++) {
        UINT64 at = (UINT64)Table->Entry[i].Lba * 2048;
        if (at + Table->Entry[i].Size > Size) Fatal("That isn't an ApexOS disc image.");
        AddFile(Table->Entry[i].Name, Img + at, Table->Entry[i].Size);
    }
    AddFile("\\APEX\\RAMCD.ISO", Img, (UINT32)Size);
}

/* Rufus's FAT32 copy: from the partition's start to the end of its last cluster in use */
static VOID LoadFatImage(EFI_BLOCK_IO *Part)
{
    MEDIA m = { Part, 0, 0 };
    UINT8 bs[512];
    if (!MediaRead(&m, 0, bs, 512) || bs[510] != 0x55 || bs[511] != 0xAA || *(UINT16 *)(bs + 11) != 512 || !bs[13] ||
        *(UINT16 *)(bs + 22) != 0)
        Fatal("the USB drive must be FAT32 (Rufus, ISO Image mode) with under 960 MB in use.");
    UINT32 spc = bs[13], fatStart = *(UINT16 *)(bs + 14), fatSize = Rd32(bs + 36);
    UINT32 dataStart = fatStart + bs[16] * fatSize;
    UINT32 total = *(UINT16 *)(bs + 19) ? *(UINT16 *)(bs + 19) : Rd32(bs + 32);
    UINT32 clusters = (total - dataStart) / spc + 2, last = 2;
    UINT8 *fat = LowPages(65536);
    for (UINT32 s = 0, idx = 0; s < fatSize && idx < clusters; s += 128) {
        UINT32 n = fatSize - s < 128 ? fatSize - s : 128;
        if (!MediaRead(&m, (UINT64)(fatStart + s) * 512, fat, n * 512)) Fatal("a disk read error occurred.");
        for (UINT32 k = 0; k < n * 128 && idx < clusters; k++, idx++)
            if (Rd32(fat + k * 4) & 0x0FFFFFFF) last = idx;
    }
    UINT64 bytes = ((UINT64)(last - 1) * spc + dataStart) * 512;
    if (bytes >= MEM_LIMIT) Fatal("the USB drive must be FAT32 (Rufus, ISO Image mode) with under 960 MB in use.");
    UINT8 *b = LowPages(bytes);
    if (!b) Fatal("not enough memory for the USB drive's files");
    for (UINT64 at = 0; at < bytes; at += 1u << 22) {
        UINTN n = bytes - at > (1u << 22) ? (1u << 22) : (UINTN)(bytes - at);
        if (!MediaRead(&m, at, b + at, n)) Fatal("a disk read error occurred.");
        if (!(at & ((1u << 26) - 1))) PrintA(".");
    }
    AddFile("\\APEX\\RAMFAT.IMG", b, (UINT32)bytes);
}

/* ------------------------------------------------------------ where we were started from */
static EFI_HANDLE WholeDevice(EFI_HANDLE Dev)
{
    /* the device path without its last node (the partition or El Torito image) */
    EFI_DEVICE_PATH *dp;
    if (Bs->HandleProtocol(Dev, &DevicePathGuid, (VOID **)&dp)) return Dev;
    UINT8 *p = (UINT8 *)dp, *lastMedia = 0;
    for (;;) {
        EFI_DEVICE_PATH *n = (EFI_DEVICE_PATH *)p;
        if (n->Type == 0x7F) break;
        if (n->Type == 4 && (n->SubType == 1 || n->SubType == 2)) lastMedia = p;   /* hard drive / CD-ROM node */
        UINTN len = n->Length[0] | (n->Length[1] << 8);
        if (len < 4) break;
        p += len;
    }
    if (!lastMedia) return Dev;
    UINTN plen = (UINTN)(lastMedia - (UINT8 *)dp);
    UINT8 *copy = Pool(plen + 4);
    memcpy(copy, dp, plen);
    copy[plen] = 0x7F; copy[plen + 1] = 0xFF; copy[plen + 2] = 4; copy[plen + 3] = 0;
    VOID *walk = copy;
    EFI_HANDLE h = 0;
    if (Bs->LocateDevicePath(&BlockIoGuid, &walk, &h) || !h) return Dev;
    return h;
}

/* an installed ApexOS on a fixed disk: its partition (FAT, with \BOOT\APXLDR.BIN whose table is in
   disk sectors); for "Press any key to boot from CD or DVD" */
static EFI_HANDLE FindInstalled(EFI_HANDLE Not)
{
    UINTN sz = 0;
    Bs->LocateHandle(ByProtocol, &SfsGuid, 0, &sz, 0);
    if (!sz) return 0;
    EFI_HANDLE *hs = Pool(sz);
    if (Bs->LocateHandle(ByProtocol, &SfsGuid, 0, &sz, hs)) return 0;
    for (UINTN i = 0; i < sz / sizeof(EFI_HANDLE); i++) {
        EFI_BLOCK_IO *bio;
        if (hs[i] == Not || Bs->HandleProtocol(hs[i], &BlockIoGuid, (VOID **)&bio) || bio->Media->RemovableMedia) continue;
        EFI_SIMPLE_FILE_SYSTEM *fs;
        EFI_FILE *root;
        if (Bs->HandleProtocol(hs[i], &SfsGuid, (VOID **)&fs) || fs->OpenVolume(fs, &root)) continue;
        UINT64 n;
        UINT8 *l = FsLoad(root, L"\\BOOT\\APXLDR.BIN", &n, 0);
        root->Close(root);
        if (!l) continue;
        for (UINT64 k = 0; k + 24 < n; k++)
            if (!memcmp(l + k, "APXBOOTTABLE", 12)) {
                if (Rd32(l + k + 16) == 9 && Rd32(l + k + 24 + 4)) return hs[i];
                break;
            }
    }
    return 0;
}

/* "Press any key to boot from CD or DVD": 5 seconds, then the hard disk */
static int OfferDisc(VOID)
{
    PrintA("Press any key to boot from CD or DVD");
    St->ConIn->Reset(St->ConIn, 0);
    for (int t = 0; t < 50; t++) {
        EFI_INPUT_KEY k;
        if (KeyPressed(&k)) { PrintA("\n"); return 1; }
        if (t % 10 == 9) PrintA(".");
        Bs->Stall(100000);
    }
    PrintA("\n");
    return 0;
}

static VOID FromFatVolume(EFI_HANDLE Dev, EFI_FILE *Root)
{
    UINT64 n;
    Ldr = FsLoad(Root, L"\\BOOT\\APXLDR.BIN", &n, 0);
    if (!Ldr) Fatal("the ApexOS boot files weren't found on this disc or disk.");
    LdrSize = (UINT32)n;
    ParseLoader();
    if (Table->Shift == 9 && Table->Entry[0].Lba) {
        /* the hard disk: the table Setup wrote, in the disk's sectors */
        MEDIA m;
        m.Mem = 0;
        if (Bs->HandleProtocol(WholeDevice(Dev), &BlockIoGuid, (VOID **)&m.Bio)) Fatal("a disk read error occurred.");
        StartMsg = "Starting from the hard disk";
        Media = 2;
        LoadTableFiles(&m, 512);
        return;
    }
    /* Rufus's FAT32 copy of the disc: the files by name, and the drive's files into memory */
    StartMsg = "Starting from the USB drive";
    for (int i = 0; i < MAX_FILES && Table->Entry[i].Size; i++) {
        CHAR16 w[48];
        AsciiToWide(w, Table->Entry[i].Name);
        UINT64 sz;
        UINT8 *b = FsLoad(Root, w, &sz, 0);
        if (!b) Fatal("a boot file is missing from the USB drive.");
        AddFile(Table->Entry[i].Name, b, (UINT32)sz);
    }
    EFI_BLOCK_IO *part;
    if (Bs->HandleProtocol(Dev, &BlockIoGuid, (VOID **)&part)) Fatal("a disk read error occurred.");
    LoadFatImage(part);
}

static VOID FindBootFiles(VOID)
{
    EFI_LOADED_IMAGE *li;
    if (Bs->HandleProtocol(Image, &LoadedImageGuid, (VOID **)&li)) Fatal("the ApexOS boot files weren't found on this disc or disk.");
    EFI_HANDLE dev = li->DeviceHandle;
    EFI_SIMPLE_FILE_SYSTEM *fs = 0;
    EFI_FILE *root = 0;
    if (!Bs->HandleProtocol(dev, &SfsGuid, (VOID **)&fs)) fs->OpenVolume(fs, &root);

    /* Setup from Windows or Linux left the disc image here */
    if (root) {
        UINT64 n;
        UINT8 *img = FsLoad(root, L"\\EFI\\ApexOS\\ApexOS.isz", &n, 0);
        if (img && n > 8 && Rd32(img) == APXLZ_MAGIC) {
            PrintA("Unpacking ApexOS Setup\n");
            UINT32 size = Rd32(img + 4);
            UINT8 *out = LowPages(size);
            if (!out) Fatal("not enough memory for the disc image");
            if (apxlz_decompress(img, (unsigned)n, out, size) != size) Fatal("That isn't an ApexOS disc image.");
            StartMsg = "Starting ApexOS Setup";
            FromImage(out, size);
            return;
        }
        img = FsLoad(root, L"\\EFI\\ApexOS\\ApexOS.iso", &n, 0);
        if (img) { StartMsg = "Starting ApexOS Setup"; FromImage(img, n); return; }
    }

    /* the disc, or its image on a USB drive */
    MEDIA m = { 0, 0, 0 };
    if (!Bs->HandleProtocol(WholeDevice(dev), &BlockIoGuid, (VOID **)&m.Bio)) {
        UINT64 off;
        UINT32 sz;
        if (IsoFind(&m, "BOOT/APXLDR.BIN", &off, &sz)) {
            int disc = m.Bio->Media->BlockSize == 2048;
            if (disc) {
                EFI_HANDLE hd = FindInstalled(dev);
                if (hd && !OfferDisc()) {
                    EFI_SIMPLE_FILE_SYSTEM *hfs;
                    EFI_FILE *hroot;
                    if (!Bs->HandleProtocol(hd, &SfsGuid, (VOID **)&hfs) && !hfs->OpenVolume(hfs, &hroot)) {
                        FromFatVolume(hd, hroot);
                        return;
                    }
                }
            }
            Ldr = LowPages(sz);
            LdrSize = sz;
            if (!Ldr || !MediaRead(&m, off, Ldr, sz)) Fatal("a disk read error occurred.");
            ParseLoader();
            LoadTableFiles(&m, 2048);
            if (!disc) { StartMsg = "Starting from the USB drive"; LoadDiscImage(&m); }
            return;
        }
    }
    /* a FAT volume: the hard disk, or Rufus's copy of the disc */
    if (!root) Fatal("the ApexOS boot files weren't found on this disc or disk.");
    FromFatVolume(dev, root);
}

/* ------------------------------------------------------------ F8 */
static UINT32 BootChoice = 1;

static VOID MenuLine(UINTN Row, const char *s, int Highlight)
{
    St->ConOut->SetCursorPosition(St->ConOut, 4, Row);
    St->ConOut->SetAttribute(St->ConOut, Highlight ? 0x70 : 0x07);
    char b[80];
    int n = 0;
    while (s[n] && n < 60) { b[n] = s[n]; n++; }
    while (n < 60) b[n++] = ' ';
    b[n] = 0;
    PrintA(b);
    St->ConOut->SetAttribute(St->ConOut, 0x07);
}

static VOID AdvancedMenu(VOID)
{
    static const char *items[] = { "Safe Mode", "Start without sound drivers", "Start without disk drivers",
                                   "Start without mouse integration", "Start with simulated Wi-Fi (test networks)",
                                   "Show boot messages (for troubleshooting)", "Start ApexOS Normally" };
    static const UINT32 values[] = { 2, 3, 4, 5, 7, 8, 1 };
    int sel = 6;
    St->ConOut->ClearScreen(St->ConOut);
    St->ConOut->SetCursorPosition(St->ConOut, 25, 1);
    PrintA("Advanced Boot Options");
    St->ConOut->SetCursorPosition(St->ConOut, 1, 3);
    PrintA("Choose Advanced Options for: ApexOS");
    St->ConOut->SetCursorPosition(St->ConOut, 1, 4);
    PrintA("(Use the arrow keys to highlight your choice.)");
    St->ConOut->SetCursorPosition(St->ConOut, 1, 23);
    PrintA("ENTER=Choose");
    for (;;) {
        for (int i = 0; i < 7; i++) MenuLine(6 + i + (i == 6), items[i], i == sel);
        EFI_INPUT_KEY k;
        UINTN idx;
        Bs->WaitForEvent(1, &St->ConIn->WaitForKey, &idx);
        if (!KeyPressed(&k)) continue;
        if (k.ScanCode == SCAN_UP && sel > 0) sel--;
        else if (k.ScanCode == SCAN_DOWN && sel < 6) sel++;
        else if (k.UnicodeChar == '9') { BootChoice = 6; break; }
        else if (k.UnicodeChar == 13) { BootChoice = values[sel]; break; }
    }
    St->ConOut->ClearScreen(St->ConOut);
}

static VOID PollF8(UINTN Tenths)
{
    for (UINTN t = 0; t < Tenths; t++) {
        EFI_INPUT_KEY k;
        while (KeyPressed(&k))
            if (k.ScanCode == SCAN_F8 || k.UnicodeChar == '8') { AdvancedMenu(); return; }
        Bs->Stall(100000);
    }
}

/* ------------------------------------------------------------ the screen */
static BOOT_FRAMEBUFFER Fb;
static BOOT_VIDEO_MODES Vm;
static UINT32 GopModeUsed;

static VOID SetupVideo(VOID)
{
    EFI_GOP *gop;
    EFI_HANDLE gh = 0;
    UINTN sz = sizeof(gh);
    if (Bs->LocateHandle(ByProtocol, &GopGuid, 0, &sz, &gh) && sz > sizeof(gh)) {
        EFI_HANDLE *hs = Pool(sz);
        if (!Bs->LocateHandle(ByProtocol, &GopGuid, 0, &sz, hs)) gh = hs[0];
    }
    if (!gh || Bs->HandleProtocol(gh, &GopGuid, (VOID **)&gop)) Fatal("the firmware has no graphics framebuffer (GOP).");
    Vm.Magic = LOADER_VMODES_MAGIC;
    /* the monitor's own size */
    EFI_EDID *ed;
    if (!Bs->HandleProtocol(gh, &EdidActiveGuid, (VOID **)&ed) || !Bs->HandleProtocol(gh, &EdidFoundGuid, (VOID **)&ed)) {
        if (ed->SizeOfEdid >= 128) {
            UINT8 *d = ed->Edid + 54;
            Vm.EdidWidth = (UINT16)(d[2] | ((d[4] & 0xF0) << 4));
            Vm.EdidHeight = (UINT16)(d[5] | ((d[7] & 0xF0) << 4));
        }
    }
    /* EDITION.INI's choice, in a small boot file */
    for (UINT32 i = 0; i < FileCount; i++) {
        if (Files[i].Size > 4096 || Files[i].Size < 16) continue;
        for (UINT32 k = 0; k + 11 < Files[i].Size; k++)
            if (!memcmp(Files[i].Data + k, "Resolution=", 11)) {
                const UINT8 *p = Files[i].Data + k + 11;
                UINT32 w = 0, h = 0;
                while (*p >= '0' && *p <= '9') w = w * 10 + (*p++ - '0');
                if ((*p | 0x20) == 'x') { p++; while (*p >= '0' && *p <= '9') h = h * 10 + (*p++ - '0'); }
                if (w && h) { Vm.SavedWidth = (UINT16)w; Vm.SavedHeight = (UINT16)h; }
                break;
            }
    }
    int pick = -1, fallback = -1, best = -1;
    UINT32 bestArea = 0;
    for (UINT32 m = 0; m < gop->Mode->MaxMode; m++) {
        EFI_GOP_MODE_INFO *inf;
        UINTN isz;
        if (gop->QueryMode(gop, m, &isz, &inf)) continue;
        if (inf->PixelFormat > 1) continue;                    /* RGBX or BGRX, 32 bits */
        UINT32 w = inf->HorizontalResolution, h = inf->VerticalResolution;
        if (Vm.Count < 64) { Vm.Modes[Vm.Count].Width = (UINT16)w; Vm.Modes[Vm.Count].Height = (UINT16)h; Vm.Count++; }
        if (w == Vm.SavedWidth && h == Vm.SavedHeight) pick = (int)m;
        if (w == Vm.EdidWidth && h == Vm.EdidHeight && Vm.EdidWidth >= 800 && w <= 3840) best = (int)m;
        if (w == 1024 && h == 768) fallback = (int)m;
        if (w <= 1920 && h <= 1200 && w * h > bestArea && fallback < 0) bestArea = w * h;
    }
    int use = pick >= 0 ? pick : best >= 0 ? best : fallback >= 0 ? fallback : -1;
    if (use >= 0 && (UINT32)use != gop->Mode->Mode) gop->SetMode(gop, (UINT32)use);
    EFI_GOP_MODE_INFO *inf = gop->Mode->Info;
    if (gop->Mode->FrameBufferBase >= 0x100000000ull) Fatal("the firmware has no graphics framebuffer (GOP).");
    Fb.PhysicalBase = (UINT32)gop->Mode->FrameBufferBase;
    Fb.Width = inf->HorizontalResolution;
    Fb.Height = inf->VerticalResolution;
    Fb.Pitch = inf->PixelsPerScanLine * 4;
    Fb.BitsPerPixel = 32;
    if (inf->PixelFormat == 0) { Fb.RedPosition = 0; Fb.BluePosition = 16; }
    else { Fb.RedPosition = 16; Fb.BluePosition = 0; }
    Fb.GreenPosition = 8;
    Fb.RedSize = Fb.GreenSize = Fb.BlueSize = 8;
    Fb.VbeMode = 0xFFFF;
    GopModeUsed = gop->Mode->Mode;
}

/* ------------------------------------------------------------ off we go */
static UINT32 E820Type(UINT32 t)
{
    switch (t) {
    case EfiLoaderCode: case EfiLoaderData: case EfiBootServicesCode: case EfiBootServicesData: case EfiConventionalMemory:
        return 1;
    case EfiACPIReclaimMemory: return 3;
    case EfiACPIMemoryNVS: return 4;
    case EfiUnusableMemory: return 5;
    default: return 2;
    }
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE ImageHandle, EFI_SYSTEM_TABLE *SystemTable)
{
    St = SystemTable;
    Bs = St->BootServices;
    Image = ImageHandle;
    Bs->SetWatchdogTimer(0, 0, 0, 0);
    St->ConOut->ClearScreen(St->ConOut);
    PrintA("ApexOS Boot Manager (UEFI, ");
    PrintDec(sizeof(VOID *) * 8);
    PrintA("-bit firmware)\n");

    FindBootFiles();
    PrintA("Press F8 for Advanced Boot Options\n");
    PollF8(10);
    PrintA(StartMsg);
    PrintA("\n");

    /* what APXLDR and the kernel take for themselves below 1 MB, kept from the firmware's own
       allocations from now on (a page the firmware already uses there is left to luck) */
    for (EFI_PHYSICAL_ADDRESS a = 0x5000; a < 0xA0000; a += 4096) {
        EFI_PHYSICAL_ADDRESS p = a;
        Bs->AllocatePages(AllocateAddress, EfiLoaderData, 1, &p);
    }
    /* the boot files go together at 16 MB: there if the firmware lets us have it now, else
       gathered below 960 MB and moved there once the firmware is gone */
    UINT64 total = 0;
    for (UINT32 i = 0; i < FileCount; i++) total += (Files[i].Size + 4095) & ~4095ull;
    if (FILES_PHYS + total > MEM_LIMIT) Fatal("there isn't room for the boot files in the first 960 MB of memory.");
    EFI_PHYSICAL_ADDRESS fixed = FILES_PHYS;
    UINT8 *gather = !Bs->AllocatePages(AllocateAddress, EfiLoaderData, (UINTN)(total >> 12), &fixed) ? (UINT8 *)(UINTN)fixed : LowPages(total);
    if (!gather) Fatal("not enough memory for the boot files");
    UINT32 at = 0;
    for (UINT32 i = 0; i < FileCount; i++) {
        memmove(gather + at, Files[i].Data, Files[i].Size);
        Files[i].Data = (UINT8 *)(UINTN)(FILES_PHYS + at);
        at += (Files[i].Size + 4095) & ~4095u;
    }
    UINT8 *ldr = Pool(LdrSize);
    memcpy(ldr, Ldr, LdrSize);

    /* what the kernel wants from the firmware */
    static BOOT_EFI_INFO efi;
    efi.Magic = LOADER_EFI_MAGIC;
    efi.FirmwareBits = sizeof(VOID *) * 8;
    efi.SystemTable = (UINTN)St;
    for (UINTN i = 0; i < St->NumberOfTableEntries; i++) {
        EFI_CONFIGURATION_TABLE *c = &St->ConfigurationTable[i];
        if (GuidEq(&c->Guid, &Acpi20Guid)) efi.Rsdp = (UINTN)c->Table;
        else if (GuidEq(&c->Guid, &Acpi10Guid) && !efi.Rsdp) efi.Rsdp = (UINTN)c->Table;
    }
    UINT8 sb = 0;
    UINTN sbs = 1;
    if (!St->RuntimeServices->GetVariable(L"SecureBoot", &GlobalVarGuid, 0, &sbs, &sb)) efi.SecureBoot = sb;
    for (int i = 0; i < 31 && St->FirmwareVendor && St->FirmwareVendor[i]; i++) efi.FirmwareVendor[i] = (char)St->FirmwareVendor[i];

    SetupVideo();
    efi.GopMode = GopModeUsed;
    PrintA("APXEFI: boot files at ");
    PrintHex(FILES_PHYS);
    PrintA(", ACPI tables at ");
    PrintHex(efi.Rsdp);
    PrintA("\n");

    /* the memory map, then out of boot services */
    UINTN msz = 0, key, dsz;
    UINT32 dver;
    EFI_MEMORY_DESCRIPTOR *map = 0;
    Bs->GetMemoryMap(&msz, 0, &key, &dsz, &dver);
    for (int tries = 0;; tries++) {
        msz += 8 * dsz;
        map = Pool(msz);
        if (Bs->GetMemoryMap(&msz, map, &key, &dsz, &dver)) Fatal("no memory map");
        if (!Bs->ExitBootServices(Image, key)) break;
        if (tries) Fatal("ExitBootServices failed");
        Bs->FreePool(map);
        msz = 0;
        Bs->GetMemoryMap(&msz, 0, &key, &dsz, &dver);
    }

    /* ---- the firmware is gone: nothing below may call it */
    if ((UINTN)gather != FILES_PHYS) memmove((VOID *)(UINTN)FILES_PHYS, gather, total);
    memset((VOID *)(UINTN)LOADER_BLOCK_PHYS, 0, 4096);
    LOADER_PARAMETER_BLOCK *lb = (LOADER_PARAMETER_BLOCK *)(UINTN)LOADER_BLOCK_PHYS;
    UINT32 n = 0;
    for (UINTN o = 0; o + dsz <= msz && n < LOADER_MAX_MEMDESC; o += dsz) {
        EFI_MEMORY_DESCRIPTOR *d = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)map + o);
        UINT64 base = d->PhysicalStart, len = d->NumberOfPages << 12;
        UINT32 t = E820Type(d->Type);
        if (n && lb->MemoryDescriptors[n - 1].Type == t &&
            lb->MemoryDescriptors[n - 1].BaseAddress + lb->MemoryDescriptors[n - 1].Length == base) {
            lb->MemoryDescriptors[n - 1].Length += len;
            continue;
        }
        lb->MemoryDescriptors[n].BaseAddress = base;
        lb->MemoryDescriptors[n].Length = len;
        lb->MemoryDescriptors[n].Type = t;
        lb->MemoryDescriptors[n].ExtendedAttributes = 1;
        n++;
    }
    lb->MemoryDescriptorCount = n;
    lb->Framebuffer = Fb;
    lb->BootOptions = BootChoice;
    lb->BootMedia = Media;
    lb->BootDrive = Media == 2 ? 0x80 : 0xE0;
    lb->ModuleCount = FileCount;
    for (UINT32 i = 0; i < FileCount; i++) {
        memcpy(lb->Modules[i].Name, Files[i].Name, 40);
        lb->Modules[i].PhysicalBase = (UINT32)(UINTN)Files[i].Data;
        lb->Modules[i].Size = Files[i].Size;
    }
    memcpy((VOID *)(UINTN)LOADER_VMODES_PHYS, &Vm, sizeof(Vm));
    memcpy((VOID *)(UINTN)LOADER_EFI_PHYS, &efi, sizeof(efi));
    memcpy((VOID *)(UINTN)APXLDR_PHYS, ldr, LdrSize);
    memcpy((VOID *)(UINTN)TRAMP_PHYS, TrampBin, sizeof(TrampBin));
#ifdef __x86_64__
    __asm__ volatile("cli; mov %0, %%edi; jmp *%1" :: "r"(LdrEntry), "r"((UINT64)TRAMP_PHYS) : "rdi");
#else
    __asm__ volatile("cli; mov %0, %%edi; jmp *%1" :: "r"(LdrEntry), "r"((UINT32)TRAMP_PHYS + 0x80) : "edi");
#endif
    for (;;) ;
}
