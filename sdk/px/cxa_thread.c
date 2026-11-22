/*
 * cxa_thread.c - __cxa_thread_atexit_impl for C++ POSIX programs: destructors of
 * thread_local objects, run when their thread ends (musl doesn't provide this).
 */
#include <pthread.h>
#include <stdlib.h>

struct dtor { void (*fn)(void *); void *obj; struct dtor *next; };
static pthread_key_t key;
static pthread_once_t once = PTHREAD_ONCE_INIT;

static void run(void *p)
{
    struct dtor *d = p;
    while (d) {
        struct dtor *next = d->next;
        d->fn(d->obj);
        free(d);
        d = next;
    }
}

static void make_key(void) { pthread_key_create(&key, run); }

int __cxa_thread_atexit_impl(void (*fn)(void *), void *obj, void *dso)
{
    pthread_once(&once, make_key);
    struct dtor *d = malloc(sizeof *d);
    if (!d) return -1;
    d->fn = fn;
    d->obj = obj;
    d->next = pthread_getspecific(key);
    pthread_setspecific(key, d);
    return 0;
}
