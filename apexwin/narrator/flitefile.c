/*
 * flitefile.c - Flite's files (cst_file.h) for ApexOS (Milestone 37): Narrator's voice and words
 * are built into the kernel, so Flite never opens a file; these only have to exist.
 */
#include "cst_file.h"
#include "cst_alloc.h"
#include <stdarg.h>
#include <string.h>

/* reading a voice file (.flitevox, Milestone 38): the whole file in memory, read from there */
void *calloc(size_t n, size_t s);
typedef struct { unsigned char *Data; unsigned long Size, Pos; } MEMFILE;
int NfReadFile(const char *Path, void **Data, unsigned long *Size);      /* speech.c */
void NfFreeFile(void *Data);

cst_file cst_fopen(const char *path, int mode)
{
    if (mode & (CST_OPEN_WRITE | CST_OPEN_APPEND)) return NULL;
    MEMFILE *f = calloc(1, sizeof(MEMFILE));
    if (!f) return NULL;
    void *d;
    unsigned long n;
    if (!NfReadFile(path, &d, &n)) { free(f); return NULL; }
    f->Data = d;
    f->Size = n;
    return (cst_file)f;
}
long cst_fwrite(cst_file fh, const void *buf, long size, long count) { (void)fh; (void)buf; (void)size; (void)count; return 0; }
long cst_fread(cst_file fh, void *buf, long size, long count)
{
    MEMFILE *f = (MEMFILE *)fh;
    if (!f || size <= 0) return 0;
    unsigned long want = (unsigned long)size * (unsigned long)count, left = f->Size - f->Pos;
    if (want > left) want = left - left % (unsigned long)size;
    memcpy(buf, f->Data + f->Pos, want);
    f->Pos += want;
    return (long)(want / (unsigned long)size);
}
int cst_fprintf(cst_file fh, const char *fmt, ...) { (void)fh; (void)fmt; return 0; }
int cst_sprintf(char *s, const char *fmt, ...)
{
    va_list a;
    va_start(a, fmt);
    int n = _vsnprintf(s, 4096, fmt, a);
    va_end(a);
    return n;
}
int cst_vsprintf(char *s, const char *fmt, va_list args) { return _vsnprintf(s, 4096, fmt, args); }
int cst_fclose(cst_file fh)
{
    MEMFILE *f = (MEMFILE *)fh;
    if (!f) return 0;
    NfFreeFile(f->Data);
    free(f);
    return 0;
}
int cst_fgetc(cst_file fh) { MEMFILE *f = (MEMFILE *)fh; return f && f->Pos < f->Size ? f->Data[f->Pos++] : -1; }
long cst_ftell(cst_file fh) { MEMFILE *f = (MEMFILE *)fh; return f ? (long)f->Pos : 0; }
long cst_fseek(cst_file fh, long pos, int whence)
{
    MEMFILE *f = (MEMFILE *)fh;
    if (!f) return -1;
    long base = whence == CST_SEEK_ENDREL ? (long)f->Size : whence == CST_SEEK_RELATIVE ? (long)f->Pos : 0;
    long to = base + pos;
    if (to < 0 || to > (long)f->Size) return -1;
    f->Pos = (unsigned long)to;
    return to;
}
long cst_filesize(cst_file fh) { MEMFILE *f = (MEMFILE *)fh; return f ? (long)f->Size : 0; }
cst_filemap *cst_mmap_file(const char *path) { (void)path; return NULL; }
int cst_munmap_file(cst_filemap *map) { (void)map; return 0; }
cst_filemap *cst_read_whole_file(const char *path) { (void)path; return NULL; }
int cst_free_whole_file(cst_filemap *map) { (void)map; return 0; }


/* the rest of libc Flite reaches for */
double strtod(const char *s, char **e);
double atof(const char *s) { return strtod(s, NULL); }
void *calloc(size_t n, size_t s)
{
    void *p = malloc(n * s ? n * s : 1);
    if (p) memset(p, 0, n * s);
    return p;
}
int vfprintf(FILE *f, const char *fmt, va_list ap) { (void)f; (void)fmt; (void)ap; return 0; }
void NarratorFliteFailed(void);                    /* narrator.c: ends the speaking thread */
void exit(int code) { (void)code; NarratorFliteFailed(); for (;;) { } }

/* parts of Flite ApexOS leaves out: URLs, its own audio */
int cst_urlp(const char *u) { (void)u; return 0; }
int play_wave(void *w) { (void)w; return 0; }
void *val_audio_streaming_info(const void *v) { (void)v; return NULL; }
void val_delete_audio_streaming_info(void *v) { (void)v; }
