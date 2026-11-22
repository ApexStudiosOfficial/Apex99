/*
 * flitefile.c - Flite's files (cst_file.h) for ApexOS (Milestone 37): Narrator's voice and words
 * are built into the kernel, so Flite never opens a file; these only have to exist.
 */
#include "cst_file.h"
#include "cst_alloc.h"
#include <stdarg.h>
#include <string.h>

cst_file cst_fopen(const char *path, int mode) { (void)path; (void)mode; return NULL; }
long cst_fwrite(cst_file fh, const void *buf, long size, long count) { (void)fh; (void)buf; (void)size; return count; }
long cst_fread(cst_file fh, void *buf, long size, long count) { (void)fh; (void)buf; (void)size; (void)count; return 0; }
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
int cst_fclose(cst_file fh) { (void)fh; return 0; }
int cst_fgetc(cst_file fh) { (void)fh; return -1; }
long cst_ftell(cst_file fh) { (void)fh; return 0; }
long cst_fseek(cst_file fh, long pos, int whence) { (void)fh; (void)pos; (void)whence; return -1; }
long cst_filesize(cst_file fh) { (void)fh; return 0; }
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

/* parts of Flite ApexOS leaves out: clustergen voices, URLs, its own audio */
struct cst_voice_struct;
struct cst_voice_struct *cst_cg_load_voice(const char *f, const void *l) { (void)f; (void)l; return NULL; }
int cst_cg_dump_voice(const void *v, const char *f) { (void)v; (void)f; return 0; }
int cst_urlp(const char *u) { (void)u; return 0; }
int play_wave(void *w) { (void)w; return 0; }
void *val_audio_streaming_info(const void *v) { (void)v; return NULL; }
void val_delete_audio_streaming_info(void *v) { (void)v; }
void val_delete_cg_db(void *v) { (void)v; }
