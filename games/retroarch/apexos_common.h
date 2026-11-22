/* apexos_common.h - RetroArch on ApexOS: the window the video, input and audio drivers share */
#ifndef APEXOS_COMMON_H
#define APEXOS_COMMON_H
#include <stdint.h>
#include <stdbool.h>
#include "apexpx.h"

#define APEXOS_KEYS 512                 /* PC scan codes, | 0x100 for E0 keys */

typedef struct apexos_state
{
   int      win;
   int      width, height;              /* the client area */
   bool     quit, focused;
   uint8_t  keys[APEXOS_KEYS];
   int      mouse_x, mouse_y;
   int      mouse_dx, mouse_dy;         /* movement since the input driver last looked */
   int      wheel;
   uint8_t  buttons;                    /* 1 left, 2 right, 4 middle */
   bool     captured;
} apexos_state_t;

extern apexos_state_t apexos;

/* the window (made on first use) */
int  apexos_window(unsigned width, unsigned height);
/* reads every waiting event; key changes go to the keyboard callback */
void apexos_pump(void);
void apexos_set_key_callback(void (*cb)(unsigned scan, bool down, int ch, int mods));
#endif
