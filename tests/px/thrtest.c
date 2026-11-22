/* thrtest.c - threads that end while others free their stacks (the M20 RetroArch stop 0x50):
   creates and joins short-lived threads over and over while another thread keeps reusing the
   memory their stacks were in. Prints "thrtest: ok" if ApexOS survives. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>

static volatile int stop;
static void *worker(void *arg) { volatile int x = 0; for (int i = 0; i < 2000; i++) x += i; return arg; }
static void *scribbler(void *arg)
{
    (void)arg;
    while (!stop) {
        void *p = mmap(0, 256 * 1024, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
        if (p != MAP_FAILED) { memset(p, 0, 256 * 1024); munmap(p, 256 * 1024); }
    }
    return 0;
}
int main(void)
{
    pthread_t s;
    pthread_create(&s, 0, scribbler, 0);
    for (int i = 0; i < 3000; i++) {
        pthread_t t[4];
        for (int k = 0; k < 4; k++) pthread_create(&t[k], 0, worker, 0);
        for (int k = 0; k < 4; k++) pthread_join(t[k], 0);
        if (i % 500 == 0) printf("thrtest: %d\n", i);
    }
    stop = 1;
    pthread_join(s, 0);
    printf("thrtest: ok\n");
    return 0;
}
