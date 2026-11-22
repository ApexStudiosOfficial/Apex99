/*
 * crt.h - msvcrt inside the Win32 subsystem: each program's runtime state and shared helpers.
 */
#ifndef _CRT_H_
#define _CRT_H_
#include "w32.h"
#ifndef __cdecl
#define __cdecl __attribute__((cdecl))
#endif

#ifndef GENERIC_READ
#define GENERIC_READ        0x80000000
#define GENERIC_WRITE       0x40000000
#endif
#ifndef CREATE_NEW
#define CREATE_NEW          1
#define CREATE_ALWAYS       2
#define OPEN_EXISTING       3
#define OPEN_ALWAYS         4
#define TRUNCATE_EXISTING   5
#endif
#ifndef FILE_SHARE_READ
#define FILE_SHARE_READ     1
#define FILE_SHARE_WRITE    2
#endif
#ifndef INVALID_FILE_ATTRIBUTES
#define INVALID_FILE_ATTRIBUTES 0xFFFFFFFF
#endif
typedef unsigned short wchar_t_;
#define wchar_t WCHAR
typedef ULONG size_t_;
typedef LONG intptr_t;

/* FILE, laid out as Visual C++ has it (programs may look inside) */
typedef struct {
    char *_ptr;
    int _cnt;
    char *_base;
    int _flag;
    int _file;
    int _charbuf;
    int _bufsiz;
    char *_tmpfname;
} CRTFILE;
#define CRT_IOB 20
#define CRT_STREAMS 512
#define CRT_IOREAD 0x0001
#define CRT_IOWRT 0x0002
#define CRT_IOMYBUF 0x0008
#define CRT_IOEOF 0x0010
#define CRT_IOERR 0x0020
#define CRT_IOSTRG 0x0040
#define CRT_IORW 0x0080

/* the low-level files */
#define CRT_FDS 512
#define CRT_FOPEN 0x01
#define CRT_FEOF 0x02
#define CRT_FAPPEND 0x20
#define CRT_FDEV 0x40
#define CRT_FTEXT 0x80
typedef struct { HANDLE Handle; UCHAR Flags; CHAR Pending; BOOLEAN HasPending; } CRTFD;

#define CRT_O_RDONLY 0x0000
#define CRT_O_WRONLY 0x0001
#define CRT_O_RDWR 0x0002
#define CRT_O_APPEND 0x0008
#define CRT_O_CREAT 0x0100
#define CRT_O_TRUNC 0x0200
#define CRT_O_EXCL 0x0400
#define CRT_O_TEXT 0x4000
#define CRT_O_BINARY 0x8000

/* errno values */
#define CRT_EPERM 1
#define CRT_ENOENT 2
#define CRT_EINTR 4
#define CRT_EIO 5
#define CRT_EBADF 9
#define CRT_EAGAIN 11
#define CRT_ENOMEM 12
#define CRT_EACCES 13
#define CRT_EEXIST 17
#define CRT_ENOTDIR 20
#define CRT_EISDIR 21
#define CRT_EINVAL 22
#define CRT_EMFILE 24
#define CRT_ENOSPC 28
#define CRT_ESPIPE 29
#define CRT_EDOM 33
#define CRT_ERANGE 34
#define CRT_ENOTEMPTY 41
#define CRT_EILSEQ 42

/* character classes (_pctype) */
#define _UPPER 0x1
#define _LOWER 0x2
#define _DIGIT 0x4
#define _SPACE 0x8
#define _PUNCT 0x10
#define _CONTROL 0x20
#define _BLANK 0x40
#define _HEX 0x80
#define _ALPHA 0x0100

typedef struct { int tm_sec, tm_min, tm_hour, tm_mday, tm_mon, tm_year, tm_wday, tm_yday, tm_isdst; } CRTTM_;

/* everything a program's msvcrt keeps */
typedef struct _CRT {
    /* the data exports */
    CRTFILE Iob[CRT_IOB];
    int Argc;
    char **Argv;
    WCHAR **Wargv;
    char **Environ;
    WCHAR **Wenviron;
    char **InitEnv;
    WCHAR **WinitEnv;
    char *Acmdln;
    WCHAR *Wcmdln;
    int Commode, Fmode;
    char *Pgmptr;
    WCHAR *Wpgmptr;
    const unsigned short *Pctype, *Pwctype;
    int MbCurMax;
    unsigned char Mbctype[257];
    unsigned int Osver, Winver, Winmajor, Winminor, Osplatform;
    double Huge;
    CLONG Timezone;
    int Daylight;
    char *Tzname[2];
    int SysNerr;
    char *SysErrlist[44];
    int AdjustFdiv;
    unsigned int LcCodepage, LcCollateCp;
    int SetlcActive, UnguardedReadlc;
    char Mbcasemap[256];
    /* the rest */
    int Errno;
    unsigned CLONG Doserrno;
    int AppType, ErrorMode, NewMode, FpeCode;
    PVOID MathErr, NewHandler;
    PVOID *AtExit;
    int AtExitCount, AtExitCap;
    BOOLEAN Exiting;
    PVOID Signals[32];
    PVOID XcptPtrs;
    unsigned int Rand;
    ULONGLONG StartTick;
    CRTTM_ Tm;
    char TimeBuf[32];
    WCHAR WTimeBuf[32];
    char TzStd[8], TzDst[8];
    char *StrtokNext;
    WCHAR *WcstokNext;
    char ErrBuf[96];
    char TmpName[32];
    unsigned TmpCount;
    CRTFD Fd[CRT_FDS];
    CRTFILE *Streams[CRT_STREAMS];       /* fopen beyond _iob */
    char *Bufs[CRT_IOB + CRT_STREAMS];   /* read buffers */
    PVOID Terminate, Unexpected, SeTranslator;
    PVOID CxxCurrentException;
    char EcvtBuf[352];
} CRT;

CRT *Crt(VOID);
CRT *CrtOf(PW32_PROCESS P);
VOID CrtErrnoFromWin32(DWORD e);
extern const unsigned short *CrtCType;
VOID CrtFlushAll(VOID);
LONGLONG CrtUnixFromFileTime(ULONGLONG ft);

/* prototypes the CRT files share */
void *__cdecl msvcrt_malloc(size_t n);
char *__cdecl msvcrt__strdup(const char *s);
void __cdecl msvcrt_free(void *p);
void *__cdecl msvcrt_realloc(void *p, size_t n);
void *__cdecl msvcrt_calloc(size_t n, size_t s);
void __cdecl msvcrt_exit(int code);
void __cdecl msvcrt_abort(VOID);
char *__cdecl msvcrt_getenv(const char *name);
#endif
