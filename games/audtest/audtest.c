/* audtest.c - feeds a 440 Hz tone the way a game's sound thread does (60 ms queued,
   4 ms naps) while another thread keeps the processor busy like a game's main loop.
   Prints how often the stream ran dry and how fast it played against the clock. */
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <time.h>
#include <unistd.h>
#include <stdlib.h>
#include <apexpx.h>

static volatile int Quit;
static double Now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

static void *Busy(void *p)
{
    volatile unsigned x = 1;
    while (!Quit) x = x * 1103515245u + 12345u;
    return NULL;
}

int main(int argc, char **argv)
{
    int seconds = argc > 1 ? atoi(argv[1]) : 20;
    unsigned rate = 44100;
    long s = AudStreamOpen(rate, 2);
    if (s < 0) { printf("audtest: no sound\n"); return 1; }
    pthread_t b;
    pthread_create(&b, NULL, Busy, NULL);
    short buf[512 * 2];
    double ph = 0, t0 = Now();
    unsigned long written = 0, dry = 0, minq = 1 << 30;
    int started = 0;
    while (Now() - t0 < seconds) {
        unsigned long q = AudStreamQueued(s);
        if (started) { if (q < minq) minq = q; if (!q) dry++; }
        if (q >= rate * 60 / 1000) { usleep(4000); continue; }
        for (int i = 0; i < 512; i++) { short v = (short)(8000 * sin(ph)); ph += 2 * 3.14159265 * 440 / rate; buf[i * 2] = buf[i * 2 + 1] = v; }
        written += AudStreamWrite(s, buf, 512, 2, 1);
        if (written > rate / 5) started = 1;
    }
    double el = Now() - t0;
    unsigned long played = written - AudStreamQueued(s);
    Quit = 1;
    pthread_join(b, NULL);
    printf("audtest: %.1f s, played %lu frames = %.0f Hz (stream %u Hz), queue min %lu, empty %lu times\n",
           el, played, played / el, rate, minq, dry);
    AudStreamClose(s);
    return 0;
}
