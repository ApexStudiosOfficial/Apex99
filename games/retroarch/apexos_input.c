/*  RetroArch - A frontend for libretro.
 *  ApexOS input driver: the keyboard (PC scan codes) and mouse of the ApexOS window.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 */
#include <stdint.h>
#include <stdlib.h>
#include <boolean.h>
#include <libretro.h>

#include "input/input_driver.h"
#include "input/input_keymaps.h"
#include "gfx/video_defines.h"
#include "configuration.h"
#include "retroarch.h"
#include "apexos_common.h"

/* scan code (set 1, | 0x100 for E0) -> RetroArch key */
static const struct rarch_key_map rarch_key_map_apexos[] = {
   { 0x01, RETROK_ESCAPE }, { 0x02, RETROK_1 }, { 0x03, RETROK_2 }, { 0x04, RETROK_3 }, { 0x05, RETROK_4 },
   { 0x06, RETROK_5 }, { 0x07, RETROK_6 }, { 0x08, RETROK_7 }, { 0x09, RETROK_8 }, { 0x0A, RETROK_9 },
   { 0x0B, RETROK_0 }, { 0x0C, RETROK_MINUS }, { 0x0D, RETROK_EQUALS }, { 0x0E, RETROK_BACKSPACE },
   { 0x0F, RETROK_TAB }, { 0x10, RETROK_q }, { 0x11, RETROK_w }, { 0x12, RETROK_e }, { 0x13, RETROK_r },
   { 0x14, RETROK_t }, { 0x15, RETROK_y }, { 0x16, RETROK_u }, { 0x17, RETROK_i }, { 0x18, RETROK_o },
   { 0x19, RETROK_p }, { 0x1A, RETROK_LEFTBRACKET }, { 0x1B, RETROK_RIGHTBRACKET }, { 0x1C, RETROK_RETURN },
   { 0x1D, RETROK_LCTRL }, { 0x1E, RETROK_a }, { 0x1F, RETROK_s }, { 0x20, RETROK_d }, { 0x21, RETROK_f },
   { 0x22, RETROK_g }, { 0x23, RETROK_h }, { 0x24, RETROK_j }, { 0x25, RETROK_k }, { 0x26, RETROK_l },
   { 0x27, RETROK_SEMICOLON }, { 0x28, RETROK_QUOTE }, { 0x29, RETROK_BACKQUOTE }, { 0x2A, RETROK_LSHIFT },
   { 0x2B, RETROK_BACKSLASH }, { 0x2C, RETROK_z }, { 0x2D, RETROK_x }, { 0x2E, RETROK_c }, { 0x2F, RETROK_v },
   { 0x30, RETROK_b }, { 0x31, RETROK_n }, { 0x32, RETROK_m }, { 0x33, RETROK_COMMA }, { 0x34, RETROK_PERIOD },
   { 0x35, RETROK_SLASH }, { 0x36, RETROK_RSHIFT }, { 0x37, RETROK_KP_MULTIPLY }, { 0x38, RETROK_LALT },
   { 0x39, RETROK_SPACE }, { 0x3A, RETROK_CAPSLOCK }, { 0x3B, RETROK_F1 }, { 0x3C, RETROK_F2 },
   { 0x3D, RETROK_F3 }, { 0x3E, RETROK_F4 }, { 0x3F, RETROK_F5 }, { 0x40, RETROK_F6 }, { 0x41, RETROK_F7 },
   { 0x42, RETROK_F8 }, { 0x43, RETROK_F9 }, { 0x44, RETROK_F10 }, { 0x45, RETROK_NUMLOCK },
   { 0x46, RETROK_SCROLLOCK }, { 0x47, RETROK_KP7 }, { 0x48, RETROK_KP8 }, { 0x49, RETROK_KP9 },
   { 0x4A, RETROK_KP_MINUS }, { 0x4B, RETROK_KP4 }, { 0x4C, RETROK_KP5 }, { 0x4D, RETROK_KP6 },
   { 0x4E, RETROK_KP_PLUS }, { 0x4F, RETROK_KP1 }, { 0x50, RETROK_KP2 }, { 0x51, RETROK_KP3 },
   { 0x52, RETROK_KP0 }, { 0x53, RETROK_KP_PERIOD }, { 0x56, RETROK_OEM_102 }, { 0x57, RETROK_F11 },
   { 0x58, RETROK_F12 },
   { 0x11C, RETROK_KP_ENTER }, { 0x11D, RETROK_RCTRL }, { 0x135, RETROK_KP_DIVIDE }, { 0x137, RETROK_PRINT },
   { 0x138, RETROK_RALT }, { 0x147, RETROK_HOME }, { 0x148, RETROK_UP }, { 0x149, RETROK_PAGEUP },
   { 0x14B, RETROK_LEFT }, { 0x14D, RETROK_RIGHT }, { 0x14F, RETROK_END }, { 0x150, RETROK_DOWN },
   { 0x151, RETROK_PAGEDOWN }, { 0x152, RETROK_INSERT }, { 0x153, RETROK_DELETE }, { 0x15B, RETROK_LSUPER },
   { 0x15C, RETROK_RSUPER }, { 0x15D, RETROK_MENU },
   { 0, RETROK_UNKNOWN }
};

typedef struct apexos_input
{
   uint32_t mouse_rel, mouse_abs;
   unsigned wheel_up, wheel_down;
} apexos_input_t;

static void apexos_key(unsigned scan, bool down, int ch, int mods)
{
   uint16_t mod  = 0;
   unsigned code = input_keymaps_translate_keysym_to_rk(scan);
   if (mods & APEX_MOD_SHIFT) mod |= RETROKMOD_SHIFT;
   if (mods & APEX_MOD_CTRL)  mod |= RETROKMOD_CTRL;
   if (mods & APEX_MOD_ALT)   mod |= RETROKMOD_ALT;
   input_keyboard_event(down, code, (ch > 0 && ch < 127) ? (uint32_t)ch : 0, mod, RETRO_DEVICE_KEYBOARD);
}

static void *apexos_input_init(const char *joypad_driver)
{
   apexos_input_t *in = (apexos_input_t*)calloc(1, sizeof(*in));
   if (!in)
      return NULL;
   input_keymaps_init_keyboard_lut(rarch_key_map_apexos);
   apexos_set_key_callback(apexos_key);
   return in;
}

static bool apexos_key_pressed(unsigned key)
{
   unsigned sym;
   if (!key || key >= RETROK_LAST)
      return false;
   sym = rarch_keysym_lut[(enum retro_key)key];
   return sym && sym < APEXOS_KEYS && apexos.keys[sym];
}

static void apexos_keys_down(void *data, unsigned port, const uint16_t *keys, const uint8_t *bind,
      unsigned count, uint32_t *down)
{
   unsigned i;
   for (i = 0; i < count; i++)
      if (apexos_key_pressed(keys[i]))
         down[i >> 5] |= (1u << (i & 31));
}

static int16_t apexos_input_state(void *data, const input_device_driver_t *joypad,
      rarch_joypad_info_t *joypad_info, const retro_keybind_set *binds,
      unsigned port, unsigned device, unsigned idx, unsigned id)
{
   if (device == RETRO_DEVICE_KEYBOARD)
      return apexos_key_pressed(id);
   return 0;
}

static void apexos_input_poll(void *data)
{
   apexos_input_t *in = (apexos_input_t*)data;
   input_pointer_frame_t frame;
   unsigned buttons = 0;
   apexos_pump();
   in->mouse_rel = VIDEO_POS_PACK(apexos.mouse_dx, apexos.mouse_dy);
   in->mouse_abs = VIDEO_POS_PACK(apexos.mouse_x, apexos.mouse_y);
   apexos.mouse_dx = apexos.mouse_dy = 0;
   if (apexos.buttons & 1) buttons |= INPUT_POINTER_LEFT;
   if (apexos.buttons & 2) buttons |= INPUT_POINTER_RIGHT;
   if (apexos.buttons & 4) buttons |= INPUT_POINTER_MIDDLE;
   if (apexos.wheel > 0) buttons |= INPUT_POINTER_WHEEL_UP;
   if (apexos.wheel < 0) buttons |= INPUT_POINTER_WHEEL_DOWN;
   apexos.wheel  = 0;
   frame.pos     = in->mouse_abs;
   frame.rel     = in->mouse_rel;
   frame.buttons = (uint16_t)buttons;
   input_driver_publish_pointers(&frame, 1, INPUT_POINTERS_BY_MOUSE_INDEX | INPUT_POINTERS_AIM_EVERY_PORT);
}

static void apexos_input_free(void *data)
{
   apexos_set_key_callback(NULL);
   free(data);
}

static uint64_t apexos_input_get_capabilities(void *data)
{
   return (1 << RETRO_DEVICE_JOYPAD) | (1 << RETRO_DEVICE_MOUSE) | (1 << RETRO_DEVICE_KEYBOARD)
        | (1 << RETRO_DEVICE_LIGHTGUN) | (1 << RETRO_DEVICE_POINTER) | (1 << RETRO_DEVICE_ANALOG);
}

static void apexos_input_grab_mouse(void *data, bool state)
{
   apexos.captured = state;
   if (apexos.win)
      ApexWinCaptureMouse(apexos.win, state);
}

input_driver_t input_apexos = {
   apexos_input_init,
   apexos_input_poll,
   apexos_input_state,
   apexos_input_free,
   NULL,                         /* set_sensor_state */
   NULL,                         /* get_sensor_input */
   apexos_input_get_capabilities,
   "apexos",
   apexos_input_grab_mouse,
   NULL,                         /* grab_stdin */
   NULL,                         /* keypress_vibrate */
   NULL,                         /* survives_video */
   apexos_keys_down
};
