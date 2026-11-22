/*
 * crt0.c - the start of every POSIX program.
 *
 * POSIX programs are ELF images (static PIE, linked against musl), loaded and
 * relocated by ApexOS's program loader, which hands them to the POSIX subsystem.
 * The process's main thread starts here, at _start_apex, with a Linux-style
 * initial stack block (argc, argv, envp, auxv); musl's __libc_start_main takes it
 * from there to main().
 *
 * Two musl internals are replaced: __clone makes threads through ApexOS, and
 * __lookup_name resolves host names with ApexOS's DNS client.
 */
#include <stdarg.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <netdb.h>
#include <sys/socket.h>
#include "apexpx.h"

extern int main(int, char **, char **);
int __libc_start_main(int (*)(int, char **, char **), int, char **, void (*)(void), void (*)(void), void (*)(void));
static void nothing(void) {}

/* C++ registers its static destructors against this (crtbegin.o's job elsewhere) */
void *__dso_handle = &__dso_handle;

void _start_apex(long *block)
{
    __libc_start_main(main, (int)block[0], (char **)(block + 1), nothing, nothing, 0);
}

/* ---------------------------------------------------------------- threads */
int __clone(int (*func)(void *), void *stack, int flags, void *arg, ...)
{
    va_list ap;
    va_start(ap, arg);
    long *ptid = va_arg(ap, long *);
    void *tls = va_arg(ap, void *);
    long *ctid = va_arg(ap, long *);
    va_end(ap);
    return (int)PxCloneThread((void *)func, stack, arg, ptid, tls, ctid, (unsigned long)flags);
}

/* ---------------------------------------------------------------- names */
struct address { int family; unsigned scopeid; uint8_t addr[16]; int sortkey; };

int __lookup_name(struct address buf[], char canon[256], const char *name, int family, int flags)
{
    memset(buf, 0, sizeof(*buf));
    *canon = 0;
    if (family == AF_INET6) return EAI_NONAME;
    if (!name || !*name) {
        buf[0].family = AF_INET;
        if (!(flags & AI_PASSIVE)) { buf[0].addr[0] = 127; buf[0].addr[3] = 1; }
        return 1;
    }
    if (strlen(name) >= 256) return EAI_NONAME;
    uint32_t addr;
    long r = syscall(0x7A01, name, &addr);
    if (r < 0) return errno == ENOENT ? EAI_NONAME : EAI_FAIL;
    buf[0].family = AF_INET;
    memcpy(buf[0].addr, &addr, 4);
    strcpy(canon, name);
    return 1;
}
