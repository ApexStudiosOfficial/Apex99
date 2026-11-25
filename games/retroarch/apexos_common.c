/* apexos_common.c - RetroArch on ApexOS: the window and its events */
#include <string.h>
#include <unistd.h>
#include "apexos_common.h"

apexos_state_t apexos;
extern int apexos_dosbox;   /* platform_apexos.c */
static void (*key_cb)(unsigned, bool, int, int);

void apexos_set_key_callback(void (*cb)(unsigned, bool, int, int)) { key_cb = cb; }

int apexos_window(unsigned width, unsigned height)
{
   if (apexos.win)
      return apexos.win;
   apexos.win = ApexWinCreate(apexos_dosbox ? "DOSBox" : "RetroArch", width ? width : 640, height ? height : 480, 0);
   if (!apexos.win)
      return 0;
   ApexWinGetSize(apexos.win, &apexos.width, &apexos.height);
   apexos.focused = true;
   {
      /* the icon Setup put next to the program */
      char path[512];
      ssize_t n = readlink("/proc/self/exe", path, sizeof(path) - 16);
      while (n > 0 && path[n - 1] != '/')
         n--;
      if (n > 0)
      {
         memcpy(path + n, apexos_dosbox ? "DOSBOX16.AIM" : "RETROA16.AIM", 13);
         ApexWinSetIcon(apexos.win, path);
      }
   }
   return apexos.win;
}

void apexos_pump(void)
{
   APEX_EVENT e;
   if (!apexos.win)
      return;
   while (ApexWinPollEvent(apexos.win, &e))
   {
      switch (e.Type)
      {
         case APEX_EV_KEYDOWN:
         case APEX_EV_KEYUP:
         {
            bool down = e.Type == APEX_EV_KEYDOWN;
            unsigned k = (unsigned)e.Key & (APEXOS_KEYS - 1);
            apexos.keys[k] = down;
            if (key_cb)
               key_cb(k, down, down ? e.Ch : 0, e.Mods);
            break;
         }
         case APEX_EV_MOUSEMOVE:
            apexos.mouse_x   = e.X;
            apexos.mouse_y   = e.Y;
            apexos.mouse_dx += e.DX;
            apexos.mouse_dy += e.DY;
            break;
         case APEX_EV_BUTTONDOWN:
            apexos.buttons |= 1 << (e.Button - 1);
            break;
         case APEX_EV_BUTTONUP:
            apexos.buttons &= ~(1 << (e.Button - 1));
            break;
         case APEX_EV_WHEEL:
            apexos.wheel += e.Wheel;
            break;
         case APEX_EV_RESIZE:
            apexos.width  = e.W;
            apexos.height = e.H;
            break;
         case APEX_EV_FOCUS:
            apexos.focused = true;
            break;
         case APEX_EV_BLUR:
            apexos.focused = false;
            memset(apexos.keys, 0, sizeof(apexos.keys));
            break;
         case APEX_EV_MOUSELOST:
            apexos.captured = false;
            break;
         case APEX_EV_CLOSE:
            apexos.quit = true;
            break;
      }
   }
}
