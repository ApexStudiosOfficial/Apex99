/*
 * ldr.c - the program loader: maps an Apex program (a PE32 DLL-style image)
 * into memory, applies its base relocations and fills its import address
 * table from the kernel's export table (build/gen/exports.c, "apexos.dll").
 *
 * A program stays loaded once it has been started: its windows are
 * registered with the shell and may be opened again later.
 */
#include "../inc/apex.h"

#pragma pack(push, 1)
typedef struct { USHORT e_magic; USHORT pad[29]; LONG e_lfanew; } DOS_HDR;
typedef struct { USHORT Machine, NumberOfSections; ULONG TimeDateStamp, PointerToSymbolTable, NumberOfSymbols;
                 USHORT SizeOfOptionalHeader, Characteristics; } FILE_HDR;
typedef struct { ULONG VirtualAddress, Size; } DATA_DIR;
#ifdef __x86_64__
typedef struct {
    USHORT Magic; UCHAR MajorLinker, MinorLinker; ULONG SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData,
    AddressOfEntryPoint, BaseOfCode; ULONGLONG ImageBase; ULONG SectionAlignment, FileAlignment;
    USHORT MajorOs, MinorOs, MajorImage, MinorImage, MajorSubsystem, MinorSubsystem;
    ULONG Win32Version, SizeOfImage, SizeOfHeaders, CheckSum; USHORT Subsystem, DllCharacteristics;
    ULONGLONG SizeOfStackReserve, SizeOfStackCommit, SizeOfHeapReserve, SizeOfHeapCommit; ULONG LoaderFlags, NumberOfRvaAndSizes;
    DATA_DIR Dir[16];
} OPT_HDR;
#define PE_MAGIC        0x20B
#define PE_MACHINE      0x8664
#define PE_ORDINAL_FLAG 0x8000000000000000ull
#else
typedef struct {
    USHORT Magic; UCHAR MajorLinker, MinorLinker; ULONG SizeOfCode, SizeOfInitializedData, SizeOfUninitializedData,
    AddressOfEntryPoint, BaseOfCode, BaseOfData, ImageBase, SectionAlignment, FileAlignment;
    USHORT MajorOs, MinorOs, MajorImage, MinorImage, MajorSubsystem, MinorSubsystem;
    ULONG Win32Version, SizeOfImage, SizeOfHeaders, CheckSum; USHORT Subsystem, DllCharacteristics;
    ULONG SizeOfStackReserve, SizeOfStackCommit, SizeOfHeapReserve, SizeOfHeapCommit, LoaderFlags, NumberOfRvaAndSizes;
    DATA_DIR Dir[16];
} OPT_HDR;
#define PE_MAGIC        0x10B
#define PE_MACHINE      0x14C
#define PE_ORDINAL_FLAG 0x80000000u
#endif
typedef struct { CHAR Name[8]; ULONG VirtualSize, VirtualAddress, SizeOfRawData, PointerToRawData, PointerToRelocations,
                 PointerToLinenumbers; USHORT NumberOfRelocations, NumberOfLinenumbers; ULONG Characteristics; } SECTION_HDR;
typedef struct { ULONG OriginalFirstThunk, TimeDateStamp, ForwarderChain, Name, FirstThunk; } IMPORT_DESC;
#pragma pack(pop)

#define DIR_IMPORT 1
#define DIR_RELOC  5

typedef struct _LOADED {
    struct _LOADED *Next;
    WCHAR Path[260];
    PUCHAR Base, Raw;
    PAPEX_PROGRAM_ENTRY Entry;
    /* POSIX programs (ELF) */
    PVOID ElfStart, Phdr;
    ULONG Phnum;
    /* what the file looked like when it was loaded: a different disc in the drive can have a
       different program at the same path (D:\SETUP.EXE), which must not run the old one */
    ULONGLONG FileSize;
    ULONG FileHash;
} LOADED;
static LOADED *Loaded;

/* size and a hash of the first 4 KB (the PE headers: timestamp, checksum, section sizes) */
static BOOLEAN Fingerprint(PCWSTR Path, ULONGLONG *Size, ULONG *Hash)
{
    HANDLE h;
    if (!NT_SUCCESS(ZwOpenFile(&h, Path, FILE_NON_DIRECTORY_FILE))) return FALSE;
    FILE_STANDARD_INFORMATION si;
    BOOLEAN ok = FALSE;
    if (NT_SUCCESS(ZwQueryInformationFile(h, &si, sizeof(si), FileStandardInformation))) {
        UCHAR *buf = ExAllocatePoolZero(NonPagedPool, 4096, 'grPL');
        if (buf) {
            ULONG got = 0;
            LARGE_INTEGER at;
            at.QuadPart = 0;
            if (NT_SUCCESS(ZwReadFile(h, buf, 4096, &at, &got))) {
                ULONG x = 2166136261u;
                for (ULONG i = 0; i < got; i++) x = (x ^ buf[i]) * 16777619u;
                *Size = (ULONGLONG)si.EndOfFile.QuadPart;
                *Hash = x;
                ok = TRUE;
            }
            ExFreePool(buf);
        }
    }
    ZwClose(h);
    return ok;
}

static VOID Remember(LOADED *l)
{
    if (!Fingerprint(l->Path, &l->FileSize, &l->FileHash)) { l->FileSize = 0; l->FileHash = 0; }
}

PVOID LdrFindExport(PCSTR Name)
{
    ULONG lo = 0, hi = LdrExportCount;
    while (lo < hi) {
        ULONG mid = (lo + hi) / 2;
        int c = strcmp(LdrExports[mid].Name, Name);
        if (!c) return LdrExports[mid].Address;
        if (c < 0) lo = mid + 1; else hi = mid;
    }
    return NULL;
}

static BOOLEAN InImage(ULONG Rva, ULONG Len, ULONG Size) { return Rva < Size && Len <= Size - Rva; }

/* ------------------------------------------------------------ ELF: POSIX programs */
typedef struct { UCHAR Ident[16]; USHORT Type, Machine; ULONG Version, Entry, Phoff, Shoff, Flags;
                 USHORT Ehsize, Phentsize, Phnum, Shentsize, Shnum, Shstrndx; } ELF_EHDR;
typedef struct { ULONG Type, Offset, Vaddr, Paddr, Filesz, Memsz, Flags, Align; } ELF_PHDR;
typedef struct { LONG Tag; ULONG Val; } ELF_DYN;
typedef struct { ULONG Name, Value, Size; UCHAR Info, Other; USHORT Shndx; } ELF_SYM;

static NTSTATUS LdrStartPosix(PAPEX_PROGRAM_ARGS Args)
{
    for (LOADED *l = Loaded; l; l = l->Next)
        if (l->Base == Args->ImageBase) return PxStartProgram(Args, (PX_CRT_START)l->ElfStart, l->Phdr, l->Phnum);
    return STATUS_INVALID_PARAMETER;
}

#ifdef __x86_64__
BOOLEAN PxWow32Available = TRUE;   /* 32-bit POSIX programs run in compatibility mode (kernel/px/pxwow.c) */
ULONG PxWowImport(PCSTR Name);
#endif
static NTSTATUS LdrLoadElf(PCWSTR Path, PUCHAR File, ULONG Size, LOADED **Out, PCHAR Error, ULONG ErrorSize)
{
#define EFAIL(msg) do { _snprintf(Error, ErrorSize, "%s", msg); if (raw) ExFreePool(raw); return STATUS_INVALID_IMAGE_FORMAT; } while (0)
    PUCHAR raw = NULL;
    ELF_EHDR *eh = (ELF_EHDR *)File;
#ifdef __x86_64__
    if (Size >= sizeof(ELF_EHDR) && eh->Machine == 3 && !PxWow32Available)
        EFAIL("This is a 32-bit POSIX program, which this version of 64-bit ApexOS can't run yet.");
#endif
    if (Size < sizeof(ELF_EHDR) || eh->Ident[4] != 1 || eh->Ident[5] != 1 || eh->Machine != 3)
        EFAIL("This program is for a different kind of computer (ApexOS runs 32-bit x86 programs).");
    if (eh->Type != 3) EFAIL("This program can't be moved in memory (it isn't position-independent).");
    if (eh->Phentsize != sizeof(ELF_PHDR) || eh->Phoff > Size || eh->Phnum > 64 || eh->Phoff + eh->Phnum * sizeof(ELF_PHDR) > Size)
        EFAIL("The program file is damaged.");
    ELF_PHDR *ph = (ELF_PHDR *)(File + eh->Phoff);
    ULONG span = 0;
    for (ULONG i = 0; i < eh->Phnum; i++) {
        if (ph[i].Type == 3) EFAIL("This program needs a dynamic linker, which ApexOS doesn't have (link it statically).");
        if (ph[i].Type == 1 && ph[i].Vaddr + ph[i].Memsz > span) span = ph[i].Vaddr + ph[i].Memsz;
    }
    if (!span || span > (256u << 20)) EFAIL("The program file is damaged.");
    span = ALIGN_UP(span, PAGE_SIZE);
    raw = ExAllocatePoolZero(NonPagedPool, span + PAGE_SIZE, 'grPL');
    if (!raw) { _snprintf(Error, ErrorSize, "There isn't enough memory to start the program."); return STATUS_INSUFFICIENT_RESOURCES; }
    PUCHAR img = (PUCHAR)ALIGN_UP((ULONG_PTR)raw, PAGE_SIZE);
    ELF_DYN *dyn = NULL;
    for (ULONG i = 0; i < eh->Phnum; i++) {
        if (ph[i].Type == 2) dyn = (ELF_DYN *)(img + ph[i].Vaddr);
        if (ph[i].Type != 1) continue;
        if (ph[i].Offset > Size || ph[i].Filesz > Size - ph[i].Offset || ph[i].Filesz > ph[i].Memsz) EFAIL("The program file is damaged.");
        memcpy(img + ph[i].Vaddr, File + ph[i].Offset, ph[i].Filesz);
    }
    /* relocations: the image's own addresses, and its imports from apexos.dll */
    ULONG symtab = 0, strtab = 0, rel = 0, relsz = 0, jmprel = 0, pltrelsz = 0;
    for (ELF_DYN *d = dyn; d && d->Tag; d++) {
        switch (d->Tag) {
        case 6: symtab = d->Val; break;
        case 5: strtab = d->Val; break;
        case 17: rel = d->Val; break;
        case 18: relsz = d->Val; break;
        case 23: jmprel = d->Val; break;
        case 2: pltrelsz = d->Val; break;
        case 7: EFAIL("This program uses relocations ApexOS doesn't know (RELA).");
        }
    }
    for (int pass = 0; pass < 2; pass++) {
        ULONG at = pass ? jmprel : rel, len = pass ? pltrelsz : relsz;
        if (!at || !len) continue;
        if (!InImage(at, len, span)) EFAIL("The program file is damaged.");
        PULONG r = (PULONG)(img + at);
        for (ULONG k = 0; k < len / 8; k++) {
            ULONG off = r[k * 2], info = r[k * 2 + 1], type = info & 0xFF, si = info >> 8;
            if (!InImage(off, 4, span)) EFAIL("The program file is damaged.");
            PULONG p = (PULONG)(img + off);
            ULONG s = 0;
            if (type == 1 || type == 6 || type == 7) {
                ELF_SYM *sym = (ELF_SYM *)(img + symtab) + si;
                if (sym->Shndx) s = (ULONG)img + sym->Value;
                else {
                    PCSTR name = (PCSTR)(img + strtab + sym->Name);
#ifdef __x86_64__
                    PVOID a = (PVOID)(ULONG_PTR)PxWowImport(name);  /* a 32-bit stub into 64-bit ApexOS */
#else
                    PVOID a = LdrFindExport(name);
#endif
                    if (!a) {
                        if ((sym->Info >> 4) == 2) a = NULL;        /* weak: may be missing */
                        else {
                            _snprintf(Error, ErrorSize, "This program needs \"%s\", which this version of ApexOS doesn't have. It may need a newer ApexOS.", name);
                            ExFreePool(raw);
                            return STATUS_ENTRYPOINT_NOT_FOUND;
                        }
                    }
                    s = (ULONG)a;
                }
            }
            switch (type) {
            case 0: break;
            case 8: *p += (ULONG)img; break;                     /* R_386_RELATIVE */
            case 1: *p += s; break;                              /* R_386_32 */
            case 6: case 7: *p = s; break;                       /* GLOB_DAT, JMP_SLOT */
            default: EFAIL("This program uses relocations ApexOS doesn't know.");
            }
        }
    }
#undef EFAIL
    LOADED *l = ExAllocatePoolZero(NonPagedPool, sizeof(LOADED), 'grPL');
    if (!l) { ExFreePool(raw); return STATUS_INSUFFICIENT_RESOURCES; }
    wcsncpy(l->Path, Path, 259);
    l->Base = img;
    l->Raw = raw;
    l->Entry = LdrStartPosix;
    l->ElfStart = img + eh->Entry;
    /* the program headers, as loaded (PT_PHDR), or a copy in the first page */
    l->Phdr = NULL;
    for (ULONG i = 0; i < eh->Phnum; i++) if (ph[i].Type == 6) l->Phdr = img + ph[i].Vaddr;
    if (!l->Phdr && eh->Phoff + eh->Phnum * sizeof(ELF_PHDR) <= PAGE_SIZE) l->Phdr = img + eh->Phoff;
    l->Phnum = eh->Phnum;
    *Out = l;
    DbgPrint("Ldr: loaded POSIX program %S at %p (%u KB)\n", Path, img, span / 1024);
    return STATUS_SUCCESS;
}

NTSTATUS LdrLoadProgram(PCWSTR Path, PVOID *Base, PAPEX_PROGRAM_ENTRY *Entry, BOOLEAN *FirstRun, PCHAR Error, ULONG ErrorSize)
{
    *Base = NULL;
    *Entry = NULL;
    *FirstRun = FALSE;
    if (Error && ErrorSize) Error[0] = 0;
    for (LOADED **pp = &Loaded; *pp; pp = &(*pp)->Next) {
        LOADED *l = *pp;
        if (_wcsicmp(l->Path, Path)) continue;
        ULONGLONG sz;
        ULONG hash;
        if (Fingerprint(Path, &sz, &hash) && sz == l->FileSize && hash == l->FileHash) {
            *Base = l->Base; *Entry = l->Entry; return STATUS_SUCCESS;
        }
        /* the file changed (another disc, or a newer copy): load the new one. The old image
           stays in memory: windows it registered may still be open and point into it. */
        DbgPrint("Ldr: %S changed on disk; loading it again\n", Path);
        *pp = l->Next;
        break;
    }

    PUCHAR file;
    ULONG size;
    NTSTATUS st = IoReadWholeFile(Path, (PVOID *)&file, &size);
    if (!NT_SUCCESS(st)) { _snprintf(Error, ErrorSize, "The program file can't be read."); return st; }
#ifdef __x86_64__
    if (size >= 20 && !memcmp(file, "\x7f" "ELF", 4) && file[4] == 2 && *(PUSHORT)(file + 18) == 62) {
        /* a 64-bit Linux program (Milestone 39): kernel/px64 runs it in an address space of its own,
           reading the file itself at each start */
        extern NTSTATUS Px64ProgramEntry(PAPEX_PROGRAM_ARGS Args);
        ExFreePool(file);
        LOADED *l = ExAllocatePoolZero(NonPagedPool, sizeof(LOADED), 'grPL');
        if (!l) return STATUS_INSUFFICIENT_RESOURCES;
        wcsncpy(l->Path, Path, ARRAYSIZE(l->Path) - 1);
        l->Base = (PUCHAR)l;                                /* a unique value: there's no image in the kernel's space */
        l->Entry = Px64ProgramEntry;
        Remember(l);
        l->Next = Loaded;
        Loaded = l;
        *Base = l->Base;
        *Entry = l->Entry;
        *FirstRun = TRUE;
        return STATUS_SUCCESS;
    }
#endif
    if (size >= 4 && !memcmp(file, "\x7f" "ELF", 4)) {
        LOADED *l = NULL;
        st = LdrLoadElf(Path, file, size, &l, Error, ErrorSize);
        ExFreePool(file);
        if (!NT_SUCCESS(st)) return st;
        Remember(l);
        l->Next = Loaded;
        Loaded = l;
        *Base = l->Base;
        *Entry = l->Entry;
        *FirstRun = TRUE;
        return STATUS_SUCCESS;
    }
#define FAIL(msg) do { _snprintf(Error, ErrorSize, "%s", msg); ExFreePool(file); return STATUS_INVALID_IMAGE_FORMAT; } while (0)
    DOS_HDR *dos = (DOS_HDR *)file;
    if (size < sizeof(DOS_HDR) || dos->e_magic != 0x5A4D || dos->e_lfanew < 0 || (ULONG)dos->e_lfanew + 4 + sizeof(FILE_HDR) > size)
        FAIL("This isn't a program ApexOS can run.");
    if (memcmp(file + dos->e_lfanew, "PE\0\0", 4)) FAIL("This isn't a program ApexOS can run.");
    FILE_HDR *fh = (FILE_HDR *)(file + dos->e_lfanew + 4);
    OPT_HDR *oh = (OPT_HDR *)(fh + 1);
    if ((fh->Machine == 0x14C || fh->Machine == 0x8664) && fh->Machine != PE_MACHINE)
        FAIL(PE_MACHINE == 0x8664 ? "This is the 32-bit (x86) version of an Apex program. 64-bit ApexOS needs its 64-bit (x86-64) version." :
                                    "This is the 64-bit (x86-64) version of an Apex program. It needs the 64-bit edition of ApexOS.");
    if (fh->Machine != PE_MACHINE || (PUCHAR)oh + sizeof(OPT_HDR) > file + size || oh->Magic != PE_MAGIC)
        FAIL("This program is for a different kind of computer.");
    if (oh->Subsystem != 1 && oh->Subsystem != 2 && oh->Subsystem != 3 && oh->Subsystem != 9)
        FAIL("This isn't a program ApexOS can run.");
    ULONG imageSize = oh->SizeOfImage;
    if (imageSize < 0x1000 || imageSize > (64u << 20) || oh->SizeOfHeaders > size) FAIL("The program file is damaged.");
    SECTION_HDR *sec = (SECTION_HDR *)((PUCHAR)oh + fh->SizeOfOptionalHeader);
    if ((PUCHAR)(sec + fh->NumberOfSections) > file + size) FAIL("The program file is damaged.");

    /* map it: headers, then each section at its address */
    PUCHAR raw = ExAllocatePoolZero(NonPagedPool, imageSize + PAGE_SIZE, 'grPL');
    if (!raw) { ExFreePool(file); _snprintf(Error, ErrorSize, "There isn't enough memory to start the program."); return STATUS_INSUFFICIENT_RESOURCES; }
    PUCHAR img = (PUCHAR)ALIGN_UP((ULONG_PTR)raw, PAGE_SIZE);
    memcpy(img, file, MIN(oh->SizeOfHeaders, imageSize));
    for (USHORT i = 0; i < fh->NumberOfSections; i++) {
        ULONG vs = sec[i].VirtualSize ? sec[i].VirtualSize : sec[i].SizeOfRawData;
        ULONG n = MIN(sec[i].SizeOfRawData, vs);
        if (!InImage(sec[i].VirtualAddress, vs, imageSize) || (n && (sec[i].PointerToRawData > size || n > size - sec[i].PointerToRawData))) {
            ExFreePool(raw);
            FAIL("The program file is damaged.");
        }
        if (n) memcpy(img + sec[i].VirtualAddress, file + sec[i].PointerToRawData, n);
    }

    /* base relocations */
#ifdef __x86_64__
    img = (PUCHAR)((ULONG_PTR)img | 0xFFFFFFFF00000000ull);     /* the top-2 GB mirror, where kernel-model code runs */
#endif
    LONG_PTR delta = (LONG_PTR)((ULONG_PTR)img - oh->ImageBase);
    DATA_DIR rd = oh->NumberOfRvaAndSizes > DIR_RELOC ? oh->Dir[DIR_RELOC] : (DATA_DIR){ 0, 0 };
    if (delta && !rd.Size) { ExFreePool(raw); FAIL("This program can't be moved in memory (it has no relocations)."); }
    if (delta && InImage(rd.VirtualAddress, rd.Size, imageSize)) {
        PUCHAR p = img + rd.VirtualAddress, end = p + rd.Size;
        while (p + 8 <= end) {
            ULONG page = *(PULONG)p, blk = *(PULONG)(p + 4);
            if (blk < 8 || p + blk > end) break;
            PUSHORT e = (PUSHORT)(p + 8);
            for (ULONG k = 0; k < (blk - 8) / 2; k++) {
                USHORT t = e[k] >> 12, off = e[k] & 0xFFF;
                if (t == 3 && InImage(page + off, 4, imageSize)) *(PLONG)(img + page + off) += (LONG)delta;
                else if (t == 10 && InImage(page + off, 8, imageSize)) *(PLONGLONG)(img + page + off) += delta;
                else if (t != 0) { ExFreePool(raw); FAIL("The program file uses relocations ApexOS doesn't know."); }
            }
            p += blk;
        }
    }

    /* imports: everything comes from apexos.dll */
    DATA_DIR id = oh->NumberOfRvaAndSizes > DIR_IMPORT ? oh->Dir[DIR_IMPORT] : (DATA_DIR){ 0, 0 };
    if (id.Size && InImage(id.VirtualAddress, sizeof(IMPORT_DESC), imageSize)) {
        for (IMPORT_DESC *d = (IMPORT_DESC *)(img + id.VirtualAddress); InImage((ULONG)((PUCHAR)d - img), sizeof(*d), imageSize) && d->Name; d++) {
            PCSTR dll = InImage(d->Name, 1, imageSize) ? (PCSTR)(img + d->Name) : "?";
            if (_stricmp(dll, "apexos.dll")) {
                _snprintf(Error, ErrorSize, "This program needs %s, which ApexOS doesn't have.", dll);
                ExFreePool(raw); ExFreePool(file);
                return STATUS_DLL_NOT_FOUND;
            }
            PULONG_PTR names = (PULONG_PTR)(img + (d->OriginalFirstThunk ? d->OriginalFirstThunk : d->FirstThunk));
            PULONG_PTR iat = (PULONG_PTR)(img + d->FirstThunk);
            for (ULONG k = 0; InImage((ULONG)((PUCHAR)&names[k] - img), sizeof(ULONG_PTR), imageSize) && names[k]; k++) {
                if (names[k] & PE_ORDINAL_FLAG) {
                    _snprintf(Error, ErrorSize, "This program imports by number, which ApexOS doesn't support.");
                    ExFreePool(raw); ExFreePool(file);
                    return STATUS_INVALID_IMAGE_FORMAT;
                }
                PCSTR fn = InImage(names[k] + 2, 1, imageSize) ? (PCSTR)(img + names[k] + 2) : "?";
                PVOID a = LdrFindExport(fn);
                if (!a) {
                    _snprintf(Error, ErrorSize, "This program needs \"%s\", which this version of ApexOS doesn't have. It may need a newer ApexOS.", fn);
                    ExFreePool(raw); ExFreePool(file);
                    return STATUS_ENTRYPOINT_NOT_FOUND;
                }
                iat[k] = (ULONG_PTR)a;
            }
        }
    }
    ULONG entryRva = oh->AddressOfEntryPoint;      /* oh points into the file buffer: read it before freeing that */
    ExFreePool(file);
#undef FAIL
    if (!entryRva || entryRva >= imageSize) {
        ExFreePool(raw);
        _snprintf(Error, ErrorSize, "This program has no starting point.");
        return STATUS_INVALID_IMAGE_FORMAT;
    }
    LOADED *l = ExAllocatePoolZero(NonPagedPool, sizeof(LOADED), 'grPL');
    if (l) {
        wcsncpy(l->Path, Path, 259);
        l->Base = img;
        l->Raw = raw;
        l->Entry = (PAPEX_PROGRAM_ENTRY)(img + entryRva);
        Remember(l);
        l->Next = Loaded;
        Loaded = l;
    }
    DbgPrint("Ldr: loaded %S at %p (%u KB)\n", Path, img, imageSize / 1024);
    *Base = img;
    *Entry = (PAPEX_PROGRAM_ENTRY)(img + entryRva);
    *FirstRun = TRUE;
    return STATUS_SUCCESS;
}

/* a POSIX program is loaded fresh each time it starts: its C library's state lives in the image */
VOID LdrUnloadProgram(PVOID Base)
{
    for (LOADED **pp = &Loaded; *pp; pp = &(*pp)->Next) {
        LOADED *l = *pp;
        if (l->Base != Base) continue;
        *pp = l->Next;
        DbgPrint("Ldr: unloaded %S\n", l->Path);
        ExFreePool(l->Raw);
        ExFreePool(l);
        return;
    }
}
