/////////////////////////////////////////////////////////////////////////
// apexgui.cc - Bochs's display, keyboard and mouse on ApexOS (Apex Internal PC, Milestone 34).
//
// Built in place of gui/nogui.cc (tools/mkbochs.sh copies it there), so Bochs needs no changes
// to its list of display libraries: "display_library: nogui" in a .bxrc is this.
//
//  - The PC's screen is drawn straight into a 32-bit frame (Bochs's "new" text and graphics
//    interfaces) under a strip of ApexOS's own buttons: Ctrl+Alt+Del, Reset, Full screen,
//    Turn off, and the disk lights.
//  - Keys arrive as PC scan codes (set 1) from the ApexOS window and go to the PC's keyboard
//    as they are.
//  - The mouse: click in the PC's screen and it is the PC's; Ctrl+Alt gives it back (ApexOS's
//    game windows do that by themselves).
//
// Copyright (C) 2026 The ApexOS Project. Licensed like Bochs: the GNU Lesser General Public
// License, version 2 or later.
/////////////////////////////////////////////////////////////////////////

#define BX_PLUGGABLE

#include "bochs.h"
#include "gui.h"
#include "plugin.h"
#include "param_names.h"
#include "iodev.h"
#include "pc_system.h"
#include "font/vga.bitmap.h"
#include <apexpx.h>
#include <unistd.h>
#include <time.h>
#include <sys/resource.h>

#if BX_WITH_NOGUI

class bx_nogui_gui_c : public bx_gui_c {
public:
  bx_nogui_gui_c (void) {}
  DECLARE_GUI_VIRTUAL_METHODS()
  DECLARE_GUI_NEW_VIRTUAL_METHODS()
  void statusbar_setitem_specific(int element, bool active, bool w);
  void get_capabilities(Bit16u *xres, Bit16u *yres, Bit16u *bpp);
  void sim_is_idle(void);
  void set_mouse_mode_absxy(bool mode) {}
  void draw_char(Bit8u ch, Bit8u fc, Bit8u bc, Bit16u xc, Bit16u yc, Bit8u fw, Bit8u fh,
                 Bit8u fx, Bit8u fy, bool gfxcharw9, Bit8u cs, Bit8u ce, bool curs, bool font2);
  unsigned itemCount(void) { return statusitem_count; }
  const char *itemText(int i) { return statusitem[i].text; }
#if BX_SHOW_IPS
  void show_ips(Bit32u ips_count);
#endif
};

static bx_nogui_gui_c *theGui = NULL;
IMPLEMENT_GUI_PLUGIN_CODE(nogui)

#define LOG_THIS theGui->

/* ------------------------------------------------------------ the window */
#define TB_H 28                         // the strip of buttons over the PC's screen
static int win;                         // the ApexOS window
static Bit32u *frame;                   // TB_H + screen rows, Width pixels each
static unsigned W = 640, H = 480;       // the PC's screen
static Bit32u pal32[256];
static bool dirty, captured, fullscreen;
static Bit8u buttons;                   // the PC mouse's buttons
static char title[160];
static unsigned leds[BX_MAX_STATUSITEMS];
static Bit32u ips;
static bool ipsChanged;

enum { BT_CAD, BT_RESET, BT_FULL, BT_OFF, BT_COUNT };
static const char *const btText[BT_COUNT] = { "Ctrl+Alt+Del", "Reset", "Full Screen", "Turn Off" };
static int btHot = -1, btDown = -1;

static int btX(int i) { int x = 6; for (int k = 0; k < i; k++) x += (int)strlen(btText[k]) * 8 + 20 + 6; return x; }
static int btW(int i) { return (int)strlen(btText[i]) * 8 + 20; }

static void fill(int x, int y, int w, int h, Bit32u c)
{
  for (int r = y; r < y + h; r++) {
    if (r < 0 || r >= (int)(H + TB_H)) continue;
    for (int k = x; k < x + w; k++) if (k >= 0 && k < (int)W) frame[r * W + k] = c;
  }
}

// ApexOS's own lettering for the strip: Bochs's VGA font, which comes with it
static void text(int x, int y, const char *s, Bit32u c)
{
  for (; *s; s++, x += 8) {
    const unsigned char *g = bx_vgafont[(unsigned char)*s].data;
    for (int r = 0; r < 16; r++) {
      if (y + r < 0 || y + r >= TB_H) continue;
      for (int b = 0; b < 8; b++)
        if ((g[r] >> b) & 1) { int px = x + b; if (px >= 0 && px < (int)W) frame[(y + r) * W + px] = c; }
    }
  }
}

static void drawStrip(void)
{
  if (!frame) return;
  // a brushed-steel strip, like the frame of a monitor
  for (int r = 0; r < TB_H; r++) {
    Bit32u v = 0x3a + (Bit32u)(r * 0x18 / TB_H);
    fill(0, r, W, 1, (v << 16) | ((v + 4) << 8) | (v + 10));
  }
  fill(0, TB_H - 1, W, 1, 0x101418);
  for (int i = 0; i < BT_COUNT; i++) {
    int x = btX(i), w = btW(i);
    if (x + w > (int)W - 120) break;
    Bit32u face = i == btDown ? 0x1d3550 : i == btHot ? 0x4a6c90 : 0x56606c;
    fill(x, 4, w, TB_H - 9, face);
    fill(x, 4, w, 1, i == btDown ? 0x10202c : 0x8a96a4);
    fill(x, TB_H - 6, w, 1, 0x20262c);
    text(x + 10, 6, btText[i], i == BT_OFF ? 0xffc0b0 : 0xf2f4f6);
  }
  // the lights: hard disk, CD, floppy (green while the PC uses them)
  int x = (int)W - 8;
  for (int i = (int)theGui->itemCount() - 1; i >= 0 && x > 300; i--) {
    const char *t = theGui->itemText(i);
    int w = (int)strlen(t) * 8 + 8;
    x -= w + 4;
    fill(x, 6, w, TB_H - 13, leds[i] ? (leds[i] == 2 ? 0xd06020 : 0x2aa84a) : 0x2a3036);
    text(x + 4, 6, t, leds[i] ? 0xffffff : 0x8a949e);
  }
  dirty = true;
}

static void setTitle(void)
{
  char t[220];
  if (captured) snprintf(t, sizeof(t), "%s - press Ctrl+Alt to release the mouse", title);
  else snprintf(t, sizeof(t), "%s", title);
  ApexWinSetTitle(win, t);
}

static void capture(bool on)
{
  if (captured == on) return;
  captured = on;
  ApexWinCaptureMouse(win, on);
  SIM->get_param_bool(BXPN_MOUSE_ENABLED)->set(on);
  if (!on && buttons) { buttons = 0; DEV_mouse_motion(0, 0, 0, 0, 0); }
  setTitle();
}

static void powerOff(void)
{
  capture(false);
  bx_user_quit = 1;
  BX_FATAL(("The PC was turned off."));
}

static void pressCtrlAltDel(void)
{
  DEV_kbd_gen_scancode(BX_KEY_CTRL_L);
  DEV_kbd_gen_scancode(BX_KEY_ALT_L);
  DEV_kbd_gen_scancode(BX_KEY_DELETE);
  DEV_kbd_gen_scancode(BX_KEY_DELETE | BX_KEY_RELEASED);
  DEV_kbd_gen_scancode(BX_KEY_ALT_L | BX_KEY_RELEASED);
  DEV_kbd_gen_scancode(BX_KEY_CTRL_L | BX_KEY_RELEASED);
}

static void button(int i)
{
  switch (i) {
    case BT_CAD: pressCtrlAltDel(); break;
    case BT_RESET: bx_pc_system.Reset(BX_RESET_HARDWARE); break;
    case BT_FULL: fullscreen = !fullscreen; ApexWinSetFullscreen(win, fullscreen); break;
    case BT_OFF: powerOff(); break;
  }
}

/* ------------------------------------------------------------ keys: set 1 scan codes to Bochs's */
static const Bit16u keyOf[0x60] = {
  0, BX_KEY_ESC, BX_KEY_1, BX_KEY_2, BX_KEY_3, BX_KEY_4, BX_KEY_5, BX_KEY_6,                          // 00
  BX_KEY_7, BX_KEY_8, BX_KEY_9, BX_KEY_0, BX_KEY_MINUS, BX_KEY_EQUALS, BX_KEY_BACKSPACE, BX_KEY_TAB,
  BX_KEY_Q, BX_KEY_W, BX_KEY_E, BX_KEY_R, BX_KEY_T, BX_KEY_Y, BX_KEY_U, BX_KEY_I,                     // 10
  BX_KEY_O, BX_KEY_P, BX_KEY_LEFT_BRACKET, BX_KEY_RIGHT_BRACKET, BX_KEY_ENTER, BX_KEY_CTRL_L, BX_KEY_A, BX_KEY_S,
  BX_KEY_D, BX_KEY_F, BX_KEY_G, BX_KEY_H, BX_KEY_J, BX_KEY_K, BX_KEY_L, BX_KEY_SEMICOLON,             // 20
  BX_KEY_SINGLE_QUOTE, BX_KEY_GRAVE, BX_KEY_SHIFT_L, BX_KEY_BACKSLASH, BX_KEY_Z, BX_KEY_X, BX_KEY_C, BX_KEY_V,
  BX_KEY_B, BX_KEY_N, BX_KEY_M, BX_KEY_COMMA, BX_KEY_PERIOD, BX_KEY_SLASH, BX_KEY_SHIFT_R, BX_KEY_KP_MULTIPLY,   // 30
  BX_KEY_ALT_L, BX_KEY_SPACE, BX_KEY_CAPS_LOCK, BX_KEY_F1, BX_KEY_F2, BX_KEY_F3, BX_KEY_F4, BX_KEY_F5,
  BX_KEY_F6, BX_KEY_F7, BX_KEY_F8, BX_KEY_F9, BX_KEY_F10, BX_KEY_NUM_LOCK, BX_KEY_SCRL_LOCK, BX_KEY_KP_HOME,     // 40
  BX_KEY_KP_UP, BX_KEY_KP_PAGE_UP, BX_KEY_KP_SUBTRACT, BX_KEY_KP_LEFT, BX_KEY_KP_5, BX_KEY_KP_RIGHT, BX_KEY_KP_ADD, BX_KEY_KP_END,
  BX_KEY_KP_DOWN, BX_KEY_KP_PAGE_DOWN, BX_KEY_KP_INSERT, BX_KEY_KP_DELETE, 0, 0, BX_KEY_LEFT_BACKSLASH, BX_KEY_F11,   // 50
  BX_KEY_F12, 0, 0, 0, 0, 0, 0, 0,
};

static Bit32u bxKey(int code)
{
  int sc = code & 0xff;
  if (code & 0x100) {
    switch (sc) {
      case 0x1c: return BX_KEY_KP_ENTER;
      case 0x1d: return BX_KEY_CTRL_R;
      case 0x35: return BX_KEY_KP_DIVIDE;
      case 0x37: return BX_KEY_PRINT;
      case 0x38: return BX_KEY_ALT_R;
      case 0x46: return BX_KEY_CTRL_BREAK;
      case 0x47: return BX_KEY_HOME;
      case 0x48: return BX_KEY_UP;
      case 0x49: return BX_KEY_PAGE_UP;
      case 0x4b: return BX_KEY_LEFT;
      case 0x4d: return BX_KEY_RIGHT;
      case 0x4f: return BX_KEY_END;
      case 0x50: return BX_KEY_DOWN;
      case 0x51: return BX_KEY_PAGE_DOWN;
      case 0x52: return BX_KEY_INSERT;
      case 0x53: return BX_KEY_DELETE;
      case 0x5b: return BX_KEY_WIN_L;
      case 0x5c: return BX_KEY_WIN_R;
      case 0x5d: return BX_KEY_MENU;
      default: return BX_KEY_UNHANDLED;
    }
  }
  if (sc == 0x45 && (code & 0x200)) return BX_KEY_PAUSE;
  if (sc < 0x60 && (keyOf[sc] || sc == 0x1d)) return keyOf[sc];
  return BX_KEY_UNHANDLED;
}

/* ------------------------------------------------------------ bx_gui_c */
void bx_nogui_gui_c::specific_init(int argc, char **argv, unsigned headerbar_y)
{
  put("APEX");
  // display_library: nogui, options="title=<the virtual PC's name>, icon=<an .AIM>, fullscreen"
  const char *name = NULL, *icon = NULL;
  bool full = false;
  for (int i = 1; i < argc; i++) {
    if (!strncmp(argv[i], "title=", 6)) name = argv[i] + 6;
    else if (!strncmp(argv[i], "icon=", 5)) icon = argv[i] + 5;
    else if (!strcmp(argv[i], "fullscreen")) full = true;
    else parse_common_gui_options(argv[i], 0);
  }
  snprintf(title, sizeof(title), "%s - Apex Internal PC", name && *name ? name : "Virtual PC");
  int sw = 1024, sh = 768;
  ApexScreenGetSize(&sw, &sh);
  win = ApexWinCreate(title, 640, 480 + TB_H, 0);
  if (!win) BX_PANIC(("Apex Internal PC couldn't make its window"));
  if (icon && *icon) ApexWinSetIcon(win, icon);
  // the PC's text: the font of its VGA BIOS, once it loads one
  for (int i = 0; i < 256; i++)
    for (int j = 0; j < 16; j++) {
      Bit8u b = bx_vgafont[i].data[j], r = 0;
      for (int k = 0; k < 8; k++) if (b & (1 << k)) r |= 0x80 >> k;     // ours is least-significant bit first
      vga_charmap[0][i * 32 + j] = vga_charmap[1][i * 32 + j] = r;
    }
  new_gfx_api = 1;
  new_text_api = 1;
  dialog_caps = 0;
  dimension_update(640, 480);
  setTitle();
  if (full) { fullscreen = true; ApexWinSetFullscreen(win, 1); }
  // Milestone 38: a guest that never halts (MS-DOS, Windows 9x) keeps the virtual processor busy, so
  // it runs a step below ordinary programs and the rest of ApexOS stays quick (it still gets the time
  // they leave, and the balance set's boosts)
  setpriority(PRIO_PROCESS, 0, 5);
  UNUSED(headerbar_y);
}

void bx_nogui_gui_c::text_update(Bit8u *old_text, Bit8u *new_text, unsigned long cursor_x,
                                  unsigned long cursor_y, bx_vga_tminfo_t *tm_info)
{
  // drawn a character at a time by draw_char (the new text interface)
}

void bx_nogui_gui_c::graphics_tile_update(Bit8u *tile, unsigned x, unsigned y)
{
  // 8-bit modes come through here
  unsigned h = y_tilesize, w = x_tilesize;
  if (y + h > H) h = H - y;
  if (x + w > W) w = W - x;
  for (unsigned r = 0; r < h; r++) {
    Bit32u *d = frame + (TB_H + y + r) * W + x;
    Bit8u *s = tile + r * x_tilesize;
    for (unsigned k = 0; k < w; k++) d[k] = pal32[s[k]];
  }
  dirty = true;
}

bx_svga_tileinfo_t *bx_nogui_gui_c::graphics_tile_info(bx_svga_tileinfo_t *info)
{
  info->bpp = 32;
  info->pitch = W * 4;
  info->red_shift = 24; info->green_shift = 16; info->blue_shift = 8;
  info->red_mask = 0xff0000; info->green_mask = 0x00ff00; info->blue_mask = 0x0000ff;
  info->is_indexed = 0;
  info->is_little_endian = 1;
  return info;
}

Bit8u *bx_nogui_gui_c::graphics_tile_get(unsigned x0, unsigned y0, unsigned *w, unsigned *h)
{
  *w = x0 + x_tilesize > W ? W - x0 : x_tilesize;
  *h = y0 + y_tilesize > H ? H - y0 : y_tilesize;
  return (Bit8u *)(frame + (TB_H + y0) * W + x0);
}

void bx_nogui_gui_c::graphics_tile_update_in_place(unsigned x0, unsigned y0, unsigned w, unsigned h)
{
  dirty = true;
}

void bx_nogui_gui_c::draw_char(Bit8u ch, Bit8u fc, Bit8u bc, Bit16u xc, Bit16u yc, Bit8u fw, Bit8u fh,
                               Bit8u fx, Bit8u fy, bool gfxcharw9, Bit8u cs, Bit8u ce, bool curs, bool font2)
{
  Bit32u fg = pal32[fc], bg = pal32[bc];
  bool dwidth = guest_fwidth > 9;
  Bit8u *font = &vga_charmap[font2 ? 1 : 0][(ch << 5) + fy];
  Bit32u *row = frame + (TB_H + yc) * W + xc;
  if (xc + fw > W || yc + fh > H) return;
  do {
    Bit16u bits = *font++;
    bits = gfxcharw9 ? ((bits << 1) | (bits & 1)) : (bits << 1);
    if (fx) bits <<= fx;
    Bit16u mask = (curs && fy >= cs && fy <= ce) ? 0x100 : 0;
    Bit32u *p = row;
    Bit8u n = fw;
    do {
      *p++ = ((bits & 0x100) == mask) ? bg : fg;
      if (!dwidth || (n & 1)) bits <<= 1;
    } while (--n);
    row += W;
    fy++;
  } while (--fh);
  dirty = true;
}

void bx_nogui_gui_c::handle_events(void)
{
  APEX_EVENT e;
  int sw, sh;
  while (ApexWinPollEvent(win, &e)) {
    switch (e.Type) {
      case APEX_EV_KEYDOWN:
      case APEX_EV_KEYUP: {
        Bit32u k = bxKey(e.Key);
        if (k == BX_KEY_UNHANDLED) break;
        DEV_kbd_gen_scancode(e.Type == APEX_EV_KEYUP ? (k | BX_KEY_RELEASED) : k);
        break;
      }
      case APEX_EV_MOUSEMOVE:
        if (captured) {
          if (e.DX || e.DY) DEV_mouse_motion(e.DX, -e.DY, 0, buttons, 0);
        } else {
          ApexWinGetSize(win, &sw, &sh);
          int y = sh > 0 ? e.Y * (int)(H + TB_H) / sh : e.Y, x = sw > 0 ? e.X * (int)W / sw : e.X;
          int hot = -1;
          if (y < TB_H) for (int i = 0; i < BT_COUNT; i++) if (x >= btX(i) && x < btX(i) + btW(i)) hot = i;
          if (hot != btHot) { btHot = hot; drawStrip(); }
        }
        break;
      case APEX_EV_BUTTONDOWN:
      case APEX_EV_BUTTONUP: {
        Bit8u bit = e.Button == 1 ? 1 : e.Button == 2 ? 2 : 4;
        if (!captured) {
          ApexWinGetSize(win, &sw, &sh);
          int y = sh > 0 ? e.Y * (int)(H + TB_H) / sh : e.Y, x = sw > 0 ? e.X * (int)W / sw : e.X;
          if (y < TB_H) {
            int at = -1;
            for (int i = 0; i < BT_COUNT; i++) if (x >= btX(i) && x < btX(i) + btW(i)) at = i;
            if (e.Type == APEX_EV_BUTTONDOWN) btDown = at;
            else { int was = btDown; btDown = -1; if (at >= 0 && at == was) button(at); }
            drawStrip();
          } else if (e.Type == APEX_EV_BUTTONDOWN && e.Button == 1) capture(true);   // the click that takes the mouse isn't the PC's
          break;
        }
        if (e.Type == APEX_EV_BUTTONDOWN) buttons |= bit; else buttons &= ~bit;
        DEV_mouse_motion(0, 0, 0, buttons, 0);
        break;
      }
      case APEX_EV_WHEEL:
        if (captured) DEV_mouse_motion(0, 0, e.Wheel / 120, buttons, 0);
        break;
      case APEX_EV_MOUSELOST:
        if (captured) { captured = false; SIM->get_param_bool(BXPN_MOUSE_ENABLED)->set(0); buttons = 0; setTitle(); }
        break;
      case APEX_EV_BLUR:
        DEV_kbd_release_keys();
        break;
      case APEX_EV_CLOSE:
        powerOff();
        break;
      default:
        break;
    }
  }
#if BX_SHOW_IPS
  if (ipsChanged) {
    ipsChanged = false;
  }
#endif
}

void bx_nogui_gui_c::flush(void)
{
  if (!dirty || !frame) return;
  dirty = false;
  ApexWinPresent(win, frame, W, H + TB_H, W);
}

void bx_nogui_gui_c::clear_screen(void)
{
  if (frame) memset(frame + TB_H * W, 0, W * H * 4);
  dirty = true;
}

bool bx_nogui_gui_c::palette_change(Bit8u index, Bit8u red, Bit8u green, Bit8u blue)
{
  pal32[index] = ((Bit32u)red << 16) | ((Bit32u)green << 8) | blue;
  return 1;
}

void bx_nogui_gui_c::dimension_update(unsigned x, unsigned y, unsigned fheight, unsigned fwidth, unsigned bpp)
{
  guest_textmode = (fheight > 0);
  guest_fwidth = fwidth;
  guest_fheight = fheight;
  guest_xres = x;
  guest_yres = y;
  guest_bpp = bpp;
  if (x == W && y == H && frame) return;
  if (x < 320) x = 320;
  if (y < 200) y = 200;
  if (x > 2048) x = 2048;
  if (y > 1536) y = 1536;
  Bit32u *n = (Bit32u *)calloc((size_t)x * (y + TB_H), 4);
  if (!n) BX_PANIC(("no memory for a %ux%u screen", x, y));
  free(frame);
  frame = n;
  W = x;
  H = y;
  host_xres = x;
  host_yres = y;
  host_bpp = 32;
  if (!fullscreen) ApexWinSetSize(win, W, H + TB_H);
  drawStrip();
}

unsigned bx_nogui_gui_c::create_bitmap(const unsigned char *bmap, unsigned xdim, unsigned ydim) { return 0; }
unsigned bx_nogui_gui_c::headerbar_bitmap(unsigned bmap_id, unsigned alignment, void (*f)(void)) { return 0; }
void bx_nogui_gui_c::replace_bitmap(unsigned hbar_id, unsigned bmap_id) {}
void bx_nogui_gui_c::show_headerbar(void) { drawStrip(); }

int bx_nogui_gui_c::get_clipboard_text(Bit8u **bytes, Bit32s *nbytes)
{
  char buf[4096];
  int n = ApexClipboardGetText(buf, sizeof(buf));
  if (n <= 0) return 0;
  if (n >= (int)sizeof(buf)) n = sizeof(buf) - 1;
  Bit8u *b = new Bit8u[n + 1];
  memcpy(b, buf, n);
  b[n] = 0;
  *bytes = b;
  *nbytes = n;
  return 1;
}

int bx_nogui_gui_c::set_clipboard_text(char *snapshot, Bit32u len)
{
  ApexClipboardSetText(snapshot, (int)len);
  return 1;
}

void bx_nogui_gui_c::mouse_enabled_changed_specific(bool val)
{
  if (val != captured) { captured = val; ApexWinCaptureMouse(win, val); setTitle(); }
}

void bx_nogui_gui_c::statusbar_setitem_specific(int element, bool active, bool w)
{
  if (element < 0 || element >= BX_MAX_STATUSITEMS) return;
  unsigned v = active ? (w ? 2 : 1) : 0;
  if (leds[element] != v) { leds[element] = v; drawStrip(); }
}

void bx_nogui_gui_c::get_capabilities(Bit16u *xres, Bit16u *yres, Bit16u *bpp)
{
  *xres = 2048;
  *yres = 1536;
  *bpp = 32;
}

// the PC has nothing to do (it halted): give the processor back for a moment
void bx_nogui_gui_c::sim_is_idle(void)
{
  struct timespec t = { 0, 1000000 };
  nanosleep(&t, NULL);
}

#if BX_SHOW_IPS
void bx_nogui_gui_c::show_ips(Bit32u ips_count)
{
  ips = ips_count;
  ipsChanged = true;
}
#endif

void bx_nogui_gui_c::exit(void)
{
  if (win) {
    ApexWinCaptureMouse(win, 0);
    ApexWinDestroy(win);
    win = 0;
  }
}

#endif /* BX_WITH_NOGUI */
