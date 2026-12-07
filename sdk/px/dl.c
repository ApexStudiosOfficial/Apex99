/*
 * dl.c - dlopen for POSIX programs on ApexOS.
 *
 * musl's static C library can't load shared objects, so programs that load
 * plug-ins (RetroArch's emulator cores) link this instead. It loads an i386 ELF
 * shared object into memory, binds its undefined symbols to the program's own
 * (the program is linked with --export-dynamic, so its C library is there for the
 * plug-in to use), runs its constructors, and answers dlsym from its symbol table.
 *
 * What a plug-in may use: plain relocations (32, PC32, GLOB_DAT, JMP_SLOT,
 * RELATIVE) and symbols from the program or itself. No thread-local variables,
 * no DT_NEEDED libraries of its own.
 *
 * dl_iterate_phdr reports the plug-ins as well as the program, so a C++ plug-in's
 * own unwinder (libunwind, looking for PT_GNU_EH_FRAME) can throw and catch.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <elf.h>
#include <link.h>
#include <dlfcn.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/mman.h>
#include <sys/stat.h>

extern const Elf32_Dyn _DYNAMIC[];
extern const Elf32_Ehdr __ehdr_start;

typedef struct dlib {
    struct dlib *next;
    char *path;
    unsigned char *base;
    size_t size;
    const Elf32_Sym *syms;
    const char *strs;
    uint32_t nsyms;
    const uint32_t *hash;
    void (**fini_array)(void);
    size_t fini_count;
    void (*fini)(void);
    Elf32_Phdr *phdr;
    int phnum;
    int refs;
} dlib;

static dlib *libs;
static char err[256];
static int errset;

static void fail(const char *fmt, const char *a, const char *b)
{
    snprintf(err, sizeof(err), fmt, a ? a : "", b ? b : "");
    errset = 1;
}

char *dlerror(void)
{
    if (!errset)
        return NULL;
    errset = 0;
    return err;
}

/* the program's own exported symbols */
static const Elf32_Sym *psyms;
static const char *pstrs;
static uint32_t pnsyms;
static const uint32_t *phash;
static unsigned char *pbase;

static void program_table(void)
{
    if (pbase)
        return;
    pbase = (unsigned char *)&__ehdr_start;
    for (const Elf32_Dyn *d = _DYNAMIC; d->d_tag != DT_NULL; d++) {
        if (d->d_tag == DT_SYMTAB) psyms = (const Elf32_Sym *)(pbase + d->d_un.d_ptr);
        else if (d->d_tag == DT_STRTAB) pstrs = (const char *)(pbase + d->d_un.d_ptr);
        else if (d->d_tag == DT_HASH) { phash = (const uint32_t *)(pbase + d->d_un.d_ptr); pnsyms = phash[1]; }
    }
}

static uint32_t elf_hash(const char *n)
{
    uint32_t h = 0, g;
    while (*n) {
        h = (h << 4) + (unsigned char)*n++;
        if ((g = h & 0xf0000000)) h ^= g >> 24;
        h &= ~g;
    }
    return h;
}

/* through the SysV hash table (programs and plug-ins are linked --hash-style=sysv) */
static void *find(const Elf32_Sym *syms, const char *strs, uint32_t n, const uint32_t *hash, unsigned char *base, const char *name)
{
    if (!syms)
        return NULL;
    if (hash) {
        uint32_t nb = hash[0];
        const uint32_t *bucket = hash + 2, *chain = bucket + nb;
        for (uint32_t i = bucket[elf_hash(name) % nb]; i; i = chain[i]) {
            const Elf32_Sym *s = &syms[i];
            if (s->st_shndx == SHN_UNDEF || ELF32_ST_BIND(s->st_info) == STB_LOCAL) continue;
            if (!strcmp(strs + s->st_name, name)) return base + s->st_value;
        }
        return NULL;
    }
    for (uint32_t i = 1; i < n; i++) {
        const Elf32_Sym *s = &syms[i];
        if (s->st_shndx == SHN_UNDEF || ELF32_ST_BIND(s->st_info) == STB_LOCAL)
            continue;
        if (!strcmp(strs + s->st_name, name))
            return base + s->st_value;
    }
    return NULL;
}

static void *resolve(dlib *l, const char *name, int weak)
{
    void *p;
    /* the plug-in's own definitions first (as if linked -Bsymbolic): a core's copy of
       libretro-common must not be swapped for the program's */
    if ((p = find(l->syms, l->strs, l->nsyms, l->hash, l->base, name)))
        return p;
    program_table();
    if ((p = find(psyms, pstrs, pnsyms, phash, pbase, name)))
        return p;
    for (dlib *o = libs; o; o = o->next)
        if (o != l && (p = find(o->syms, o->strs, o->nsyms, o->hash, o->base, name)))
            return p;
    if (!weak)
        fail("%s: needs \"%s\", which this program doesn't have", l->path, name);
    return NULL;
}

static int relocate(dlib *l, const Elf32_Rel *rel, size_t bytes)
{
    for (size_t i = 0; i < bytes / sizeof(Elf32_Rel); i++) {
        uint32_t type = ELF32_R_TYPE(rel[i].r_info), si = ELF32_R_SYM(rel[i].r_info);
        uint32_t *where = (uint32_t *)(l->base + rel[i].r_offset);
        uint32_t S = 0;
        if (type == R_386_NONE)
            continue;
        if (type == R_386_RELATIVE) {
            *where += (uint32_t)l->base;
            continue;
        }
        if (si) {
            const Elf32_Sym *s = &l->syms[si];
            if (s->st_shndx != SHN_UNDEF && ELF32_ST_BIND(s->st_info) == STB_LOCAL)
                S = (uint32_t)(l->base + s->st_value);
            else {
                void *p = resolve(l, l->strs + s->st_name, ELF32_ST_BIND(s->st_info) == STB_WEAK);
                if (!p && ELF32_ST_BIND(s->st_info) != STB_WEAK)
                    return -1;
                S = (uint32_t)p;
            }
        }
        switch (type) {
        case R_386_32: *where += S; break;
        case R_386_PC32: *where += S - (uint32_t)where; break;
        case R_386_GLOB_DAT:
        case R_386_JMP_SLOT: *where = S; break;
        default:
            {
                char t[16];
                snprintf(t, sizeof(t), "%u", type);
                fail("%s: has a relocation of a kind Apex99 can't do (%s)", l->path, t);
            }
            return -1;
        }
    }
    return 0;
}

static unsigned char *read_file(const char *path, size_t *size)
{
    int fd = open(path, O_RDONLY);
    struct stat st;
    unsigned char *buf;
    if (fd < 0 || fstat(fd, &st) < 0) {
        if (fd >= 0) close(fd);
        return NULL;
    }
    buf = malloc(st.st_size ? st.st_size : 1);
    if (buf && read(fd, buf, st.st_size) != st.st_size) { free(buf); buf = NULL; }
    close(fd);
    *size = st.st_size;
    return buf;
}

void *dlopen(const char *path, int mode)
{
    (void)mode;
    if (!path) {
        static dlib self;
        return &self;
    }
    for (dlib *l = libs; l; l = l->next)
        if (!strcmp(l->path, path)) { l->refs++; return l; }

    size_t fsize;
    unsigned char *file = read_file(path, &fsize);
    if (!file) { fail("%s: can't be read%s", path, ""); return NULL; }
    const Elf32_Ehdr *eh = (const Elf32_Ehdr *)file;
    if (fsize < sizeof(*eh) || memcmp(eh->e_ident, ELFMAG, SELFMAG) || eh->e_ident[EI_CLASS] != ELFCLASS32 ||
        eh->e_machine != EM_386 || eh->e_type != ET_DYN) {
        fail("%s: isn't a 32-bit x86 shared library%s", path, "");
        free(file);
        return NULL;
    }
    const Elf32_Phdr *ph = (const Elf32_Phdr *)(file + eh->e_phoff);
    uint32_t top = 0;
    const Elf32_Phdr *dynph = NULL;
    for (int i = 0; i < eh->e_phnum; i++) {
        if (ph[i].p_type == PT_LOAD && ph[i].p_vaddr + ph[i].p_memsz > top) top = ph[i].p_vaddr + ph[i].p_memsz;
        if (ph[i].p_type == PT_DYNAMIC) dynph = &ph[i];
        if (ph[i].p_type == PT_TLS) { fail("%s: uses thread-local variables, which plug-ins can't on Apex99%s", path, ""); free(file); return NULL; }
    }
    size_t size = (top + 4095) & ~4095u;
    unsigned char *base = mmap(NULL, size, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (base == MAP_FAILED) { fail("%s: not enough memory%s", path, ""); free(file); return NULL; }
    memset(base, 0, size);
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD && ph[i].p_offset + ph[i].p_filesz <= fsize)
            memcpy(base + ph[i].p_vaddr, file + ph[i].p_offset, ph[i].p_filesz);
    dlib *l = calloc(1, sizeof(*l));
    l->phdr = malloc(eh->e_phnum * sizeof(Elf32_Phdr));
    memcpy(l->phdr, ph, eh->e_phnum * sizeof(Elf32_Phdr));
    l->phnum = eh->e_phnum;
    l->path = strdup(path);
    l->base = base;
    l->size = size;
    l->refs = 1;
    free(file);
    const Elf32_Rel *rel = NULL, *jmprel = NULL;
    size_t relsz = 0, jmprelsz = 0;
    void (*init)(void) = NULL, (**init_array)(void) = NULL;
    size_t init_count = 0;
    if (dynph) {
        for (const Elf32_Dyn *d = (const Elf32_Dyn *)(base + dynph->p_vaddr); d->d_tag != DT_NULL; d++) {
            unsigned char *p = base + d->d_un.d_ptr;
            switch (d->d_tag) {
            case DT_SYMTAB: l->syms = (const Elf32_Sym *)p; break;
            case DT_STRTAB: l->strs = (const char *)p; break;
            case DT_HASH: l->hash = (const uint32_t *)p; l->nsyms = l->hash[1]; break;
            case DT_REL: rel = (const Elf32_Rel *)p; break;
            case DT_RELSZ: relsz = d->d_un.d_val; break;
            case DT_JMPREL: jmprel = (const Elf32_Rel *)p; break;
            case DT_PLTRELSZ: jmprelsz = d->d_un.d_val; break;
            case DT_INIT: init = (void (*)(void))p; break;
            case DT_INIT_ARRAY: init_array = (void (**)(void))p; break;
            case DT_INIT_ARRAYSZ: init_count = d->d_un.d_val / sizeof(void *); break;
            case DT_FINI: l->fini = (void (*)(void))p; break;
            case DT_FINI_ARRAY: l->fini_array = (void (**)(void))p; break;
            case DT_FINI_ARRAYSZ: l->fini_count = d->d_un.d_val / sizeof(void *); break;
            case DT_RELA: fail("%s: uses RELA relocations%s", path, ""); goto bad;
            }
        }
    }
    if (!l->syms || !l->strs) { fail("%s: has no symbol table%s", path, ""); goto bad; }
    if ((rel && relocate(l, rel, relsz) < 0) || (jmprel && relocate(l, jmprel, jmprelsz) < 0))
        goto bad;
    l->next = libs;
    libs = l;
    if (init) init();
    for (size_t i = 0; i < init_count; i++)
        if (init_array[i] && init_array[i] != (void (*)(void))-1) init_array[i]();
    return l;
bad:
    munmap(base, size);
    free(l->phdr);
    free(l->path);
    free(l);
    return NULL;
}

void *dlsym(void *handle, const char *name)
{
    dlib *l = handle;
    void *p = NULL;
    if (!l || !l->base) {
        program_table();
        p = find(psyms, pstrs, pnsyms, phash, pbase, name);
    } else
        p = find(l->syms, l->strs, l->nsyms, l->hash, l->base, name);
    if (!p) fail("\"%s\" isn't there%s", name, "");
    return p;
}

int dlclose(void *handle)
{
    dlib *l = handle;
    if (!l || !l->base || --l->refs > 0)
        return 0;
    for (size_t i = l->fini_count; i > 0; i--)
        if (l->fini_array[i - 1] && l->fini_array[i - 1] != (void (*)(void))-1) l->fini_array[i - 1]();
    if (l->fini) l->fini();
    for (dlib **pp = &libs; *pp; pp = &(*pp)->next)
        if (*pp == l) { *pp = l->next; break; }
    munmap(l->base, l->size);
    free(l->phdr);
    free(l->path);
    free(l);
    return 0;
}

int dl_iterate_phdr(int (*cb)(struct dl_phdr_info *, size_t, void *), void *data)
{
    const Elf32_Ehdr *eh = &__ehdr_start;
    const Elf32_Phdr *ph = (const Elf32_Phdr *)((const unsigned char *)eh + eh->e_phoff);
    struct dl_phdr_info info;
    memset(&info, 0, sizeof(info));
    uintptr_t bias = (uintptr_t)eh;
    for (int i = 0; i < eh->e_phnum; i++)
        if (ph[i].p_type == PT_LOAD && ph[i].p_offset == 0) { bias = (uintptr_t)eh - ph[i].p_vaddr; break; }
    info.dlpi_addr = bias;
    info.dlpi_name = "";
    info.dlpi_phdr = ph;
    info.dlpi_phnum = eh->e_phnum;
    int r = cb(&info, sizeof(info), data);
    for (dlib *l = libs; l && !r; l = l->next) {
        memset(&info, 0, sizeof(info));
        info.dlpi_addr = (uintptr_t)l->base;
        info.dlpi_name = l->path;
        info.dlpi_phdr = l->phdr;
        info.dlpi_phnum = l->phnum;
        r = cb(&info, sizeof(info), data);
    }
    return r;
}

int dladdr(const void *addr, Dl_info *info)
{
    (void)addr;
    memset(info, 0, sizeof(*info));
    return 0;
}
