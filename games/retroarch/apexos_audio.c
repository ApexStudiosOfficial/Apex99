/*  RetroArch - A frontend for libretro.
 *  ApexOS audio driver: a sound stream from ApexOS (AudStreamOpen) at the sound
 *  card's own rate, kept about as full as the latency setting asks.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 */
#include <stdlib.h>
#include <unistd.h>
#include <boolean.h>
#include "audio/audio_driver.h"
#include "verbosity.h"
#include "apexos_common.h"

typedef struct apexos_audio
{
   long stream;
   unsigned rate;
   size_t cap;                          /* frames we let queue up */
   bool nonblock, running;
   bool stuck;                          /* the card stopped taking samples */
   size_t stuck_q;
   uint64_t written;
} apexos_audio_t;

static void *apexos_audio_init(const char *device, unsigned rate, unsigned latency, unsigned *new_rate)
{
   apexos_audio_t *a;
   unsigned hw = AudStreamOutputRate();
   if (!hw)
      return NULL;
   if (!(a = (apexos_audio_t*)calloc(1, sizeof(*a))))
      return NULL;
   a->rate   = hw;
   a->stream = AudStreamOpen(hw, 2);
   if (a->stream < 0)
   {
      free(a);
      return NULL;
   }
   if (latency < 32)
      latency = 32;
   a->cap     = (size_t)hw * latency / 1000;
   a->running = true;
   if (new_rate)
      *new_rate = hw;
   RARCH_LOG("[ApexOS] Audio: %u Hz, %u ms.\n", hw, latency);
   return a;
}

static size_t queued(apexos_audio_t *a) { return AudStreamQueued(a->stream); }

static ssize_t apexos_audio_write(void *data, const void *s, size_t len)
{
   apexos_audio_t *a = (apexos_audio_t*)data;
   const int16_t *p  = (const int16_t*)s;
   size_t frames     = len / 4, done = 0;
   int stalled = 0;
   while (done < frames)
   {
      size_t q = queued(a), room = q < a->cap ? a->cap - q : 0, n;
      if (a->stuck && q != a->stuck_q)
         a->stuck = false;
      if (!room)
      {
         /* a sound card that stopped taking samples mustn't stop the game: after
            100 ms without progress, sound is dropped until it moves again */
         if (a->nonblock || a->stuck)
            break;
         if (++stalled > 50)
         {
            a->stuck   = true;
            a->stuck_q = q;
            RARCH_WARN("[ApexOS] Audio: the sound card isn't playing; sound is off until it does.\n");
            break;
         }
         usleep(2000);
         continue;
      }
      stalled = 0;
      n = frames - done < room ? frames - done : room;
      n = AudStreamWrite(a->stream, p + done * 2, n, 2, 1);
      if (!n)
         break;
      done      += n;
      a->written += n;
   }
   return (ssize_t)(done * 4);
}

static bool apexos_audio_stop(void *data) { ((apexos_audio_t*)data)->running = false; return true; }
static bool apexos_audio_start(void *data, bool is_shutdown) { ((apexos_audio_t*)data)->running = true; return true; }
static bool apexos_audio_alive(void *data) { return ((apexos_audio_t*)data)->running; }
static void apexos_audio_set_nonblock_state(void *data, bool state) { ((apexos_audio_t*)data)->nonblock = state; }

static void apexos_audio_free(void *data)
{
   apexos_audio_t *a = (apexos_audio_t*)data;
   if (!a)
      return;
   AudStreamClose(a->stream);
   free(a);
}

static bool apexos_audio_use_float(void *data) { return false; }

static size_t apexos_audio_write_avail(void *data)
{
   apexos_audio_t *a = (apexos_audio_t*)data;
   size_t q = queued(a);
   return q < a->cap ? (a->cap - q) * 4 : 0;
}

static size_t apexos_audio_buffer_size(void *data) { return ((apexos_audio_t*)data)->cap * 4; }

audio_driver_t audio_apexos = {
   apexos_audio_init,
   apexos_audio_write,
   apexos_audio_stop,
   apexos_audio_start,
   apexos_audio_alive,
   apexos_audio_set_nonblock_state,
   apexos_audio_free,
   apexos_audio_use_float,
   "apexos",
   NULL,                      /* device_list_new */
   NULL,                      /* device_list_free */
   apexos_audio_write_avail,
   apexos_audio_buffer_size,
};
