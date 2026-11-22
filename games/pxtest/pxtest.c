#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <dirent.h>
#include <unistd.h>
#include <time.h>
#include <math.h>
#include <sys/stat.h>

static void *worker(void *arg)
{
    int n = (int)(long)arg;
    double s = 0;
    for (int i = 1; i < 200000; i++) s += sqrt((double)i) / i;
    printf("thread %d: sum %.4f\n", n, s);
    return (void *)(long)(n * 10);
}

static __thread int tlsvar = 5;

int main(int argc, char **argv)
{
    printf("hello from musl on ApexOS! argc=%d argv[0]=%s\n", argc, argv[0]);
    char cwd[256];
    printf("cwd: %s\n", getcwd(cwd, sizeof(cwd)));
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    printf("monotonic %lld.%09ld, time %lld\n", (long long)ts.tv_sec, ts.tv_nsec, (long long)time(NULL));
    char *big = malloc(32 << 20);
    printf("malloc 32MB: %p\n", big);
    if (big) { memset(big, 1, 32 << 20); free(big); }
    pthread_t t[3];
    for (int i = 0; i < 3; i++) pthread_create(&t[i], NULL, worker, (void *)(long)i);
    for (int i = 0; i < 3; i++) { void *r; pthread_join(t[i], &r); printf("joined %d -> %ld\n", i, (long)r); }
    printf("tls %d\n", tlsvar);
    FILE *f = fopen("/a/pxtest.txt", "w");
    if (!f) { f = fopen("/a/pxtest.txt", "w"); }
    printf("fopen: %p\n", (void *)f);
    if (f) { fprintf(f, "written by pxtest %d\n", 42); fclose(f); }
    f = fopen("../a/./pxtest.txt", "r");
    char line[100] = "";
    if (f) { fgets(line, sizeof(line), f); fclose(f); }
    printf("read back: %s", line);
    struct stat st;
    printf("stat: %d size %lld\n", stat("../a/./pxtest.txt", &st), (long long)st.st_size);
    DIR *d = opendir("/");
    int n = 0;
    struct dirent *e;
    while (d && (e = readdir(d))) { if (n++ < 12) printf("  /%s%s\n", e->d_name, e->d_type == DT_DIR ? "/" : ""); }
    if (d) closedir(d);
    printf("%d entries in /\n", n);
    usleep(200000);
    printf("done, exiting with 7\n");
    return 7;
}
