/* posix_glibstubs.c - see posix_glibstubs.h */
#ifdef WITH_POSIX_GLIB_STUBS
#include "fluidsynth_priv.h"
#include "fluid_sys.h"
#include <string.h>
#include <time.h>
#include <errno.h>

int fluid_g_file_test(const char *path, int flags)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (flags & G_FILE_TEST_EXISTS) return 1;
    if (flags & G_FILE_TEST_IS_REGULAR) return S_ISREG(st.st_mode);
    return 0;
}

double fluid_g_get_monotonic_time(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec * 1000000.0 + ts.tv_nsec / 1000.0;
}

void fluid_g_rec_mutex_init(pthread_mutex_t *m)
{
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(m, &a);
    pthread_mutexattr_destroy(&a);
}

static void *g_thread_wrapper(void *info_)
{
    GThread *info = (GThread *)info_;
    info->func(info->data);
    if (!info->joinable) free(info);
    return NULL;
}

GThread *fluid_g_thread_create(GThreadFunc func, void *data, int joinable, GError **error)
{
    static GError error_container;
    GThread *info = (GThread *)malloc(sizeof(GThread));
    if (!info) return NULL;
    info->func = func;
    info->data = data;
    info->joinable = joinable;
    int r = pthread_create(&info->handle, NULL, g_thread_wrapper, info);
    if (error) { error_container.code = r; error_container.message = r ? strerror(r) : NULL; *error = &error_container; }
    if (r) { free(info); return NULL; }
    if (!joinable) pthread_detach(info->handle);
    return info;
}

void fluid_g_thread_join(GThread *thread)
{
    if (thread && thread->joinable) { pthread_join(thread->handle, NULL); free(thread); }
}

/* only used for settings strings: split on spaces */
int fluid_g_shell_parse_argv(const char *command_line, int *argcp, char ***argvp, void *dummy)
{
    int n = 0, cap = 8;
    char **v = (char **)malloc(sizeof(char *) * cap);
    const char *p = command_line;
    while (*p) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != ' ' && *p != '\t') p++;
        if (n + 2 > cap) { cap *= 2; v = (char **)realloc(v, sizeof(char *) * cap); }
        v[n] = (char *)malloc(p - s + 1);
        memcpy(v[n], s, p - s);
        v[n][p - s] = 0;
        n++;
    }
    v[n] = NULL;
    *argcp = n;
    *argvp = v;
    return 1;
}
#endif
