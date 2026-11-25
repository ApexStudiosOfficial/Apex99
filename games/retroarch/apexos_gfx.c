/*  RetroArch - A frontend for libretro.
 *  ApexOS video driver: the core's frame (and the menu over it) is scaled on the
 *  CPU into a window from ApexOS (ApexWinCreate), keeping the aspect ratio.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 */
#include <stdlib.h>
#include <string.h>
#include <gfx/scaler/scaler.h>
#include <gfx/video_frame.h>
#include <encodings/utf.h>

#include "verbosity.h"
#ifdef HAVE_MENU
#include "menu/menu_driver.h"
#endif
#include "gfx/font_driver.h"
#include "gfx/video_driver.h"
#include "configuration.h"
#include "retroarch.h"
#include "apexos_common.h"

typedef struct apexos_video
{
   struct scaler_ctx scaler;
   struct scaler_ctx menu_scaler;
   uint32_t *back;                      /* the window's picture, XRGB8888 */
   int back_w, back_h;
   uint32_t *menu;                      /* the menu at the window's size, ARGB8888 */
   int menu_w, menu_h;
   unsigned menu_dims;
   bool menu_rgb32, menu_active, menu_full;
   float menu_alpha;
   const void *menu_src;
   bool rgb32, smooth, keep_aspect;
   struct video_viewport vp;
   void *font;
   const font_renderer_driver_t *font_driver;
   uint8_t font_r, font_g, font_b;
} apexos_video_t;

static bool ensure(uint32_t **buf, int *bw, int *bh, int w, int h)
{
   if (*buf && *bw == w && *bh == h)
      return true;
   free(*buf);
   *buf = (uint32_t*)calloc((size_t)w * h, sizeof(uint32_t));
   *bw  = *buf ? w : 0;
   *bh  = *buf ? h : 0;
   return *buf != NULL;
}

static void apexos_gfx_free(void *data)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   if (!vid)
      return;
   free(vid->back);
   free(vid->menu);
   if (vid->font)
      vid->font_driver->free(vid->font);
   scaler_ctx_gen_reset(&vid->scaler);
   scaler_ctx_gen_reset(&vid->menu_scaler);
   free(vid);
}

static void *apexos_gfx_init(const video_info_t *video)
{
   settings_t *settings = config_get_ptr();
   apexos_video_t *vid  = (apexos_video_t*)calloc(1, sizeof(*vid));
   unsigned w = VIDEO_SCALE_W(video->dims), h = VIDEO_SCALE_H(video->dims);
   if (!vid)
      return NULL;
   if (!apexos_window(w ? w : 640, h ? h : 480))
   {
      free(vid);
      return NULL;
   }
   ApexWinSetFullscreen(apexos.win, video->fullscreen);
   vid->rgb32       = video->rgb32;
   vid->smooth      = video->smooth;
   vid->keep_aspect = video->force_aspect;
   vid->menu_alpha  = 1.0f;

   vid->scaler.scaler_type        = video->smooth ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT;
   vid->scaler.in_fmt             = video->rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGB565;
   vid->scaler.out_fmt            = SCALER_FMT_ARGB8888;
   vid->menu_scaler               = vid->scaler;
   vid->menu_scaler.scaler_type   = SCALER_TYPE_POINT;

   if (video->font_enable && font_renderer_create_default(&vid->font_driver, &vid->font,
            *settings->paths.path_font ? settings->paths.path_font : NULL,
            settings->floats.video_font_size, FONT_ATLAS_FORMAT_A8))
   {
      int r = settings->floats.video_msg_color_r * 255, g = settings->floats.video_msg_color_g * 255,
          b = settings->floats.video_msg_color_b * 255;
      vid->font_r = r < 0 ? 0 : r > 255 ? 255 : r;
      vid->font_g = g < 0 ? 0 : g > 255 ? 255 : g;
      vid->font_b = b < 0 ? 0 : b > 255 ? 255 : b;
   }
   video_driver_set_output_dims(VIDEO_SCALE_PACK(apexos.width, apexos.height));
   RARCH_LOG("[ApexOS] Video: %ux%u window, %s pixels.\n", apexos.width, apexos.height, video->rgb32 ? "32-bit" : "16-bit");
   return vid;
}

static void apexos_render_msg(apexos_video_t *vid, const char *msg, float pos_x, float pos_y)
{
   int x, y, msg_base_x, msg_base_y;
   unsigned width = vid->back_w, height = vid->back_h;
   const struct font_atlas *atlas;
   if (!vid->font)
      return;
   atlas      = vid->font_driver->get_atlas(vid->font);
   msg_base_x = pos_x * width;
   msg_base_y = (1.0f - pos_y) * height;
   {
      const struct font_glyph* (*get_glyph)(void*, uint32_t) = vid->font_driver->get_glyph;
      void *font_data                        = vid->font;
      const struct font_glyph *glyph_q       = get_glyph(font_data, '?');
      struct font_line_metrics *line_metrics = NULL;
      size_t msg_len                         = strlen(msg);
      int line_h                             = 0;
      int line_x                             = msg_base_x;
      int line_y                             = msg_base_y;
      vid->font_driver->get_line_metrics(font_data, &line_metrics);
      if (line_metrics)
         line_h = (int)line_metrics->height;
#define FONT_LAYOUT_ALIGNED 0
#define FONT_LAYOUT_LINE(line, line_width, count, bytes) \
      do { (void)(line_width); (void)(count); (void)(bytes); \
           line_x = msg_base_x; line_y = msg_base_y + (line) * line_h; } while (0)
#define FONT_LAYOUT_GLYPH(glyph, pen_x, pen_y) \
      do \
      { \
         int glyph_width  = VIDEO_SCALE_W(glyph->dims); \
         int glyph_height = VIDEO_SCALE_H(glyph->dims); \
         int base_x       = (line_x + (pen_x)) + glyph->draw_offset_x; \
         int base_y       = (line_y + (pen_y)) + glyph->draw_offset_y; \
         int max_width, max_height; \
         uint32_t *out; \
         const uint8_t *src = atlas->buffer + VIDEO_SCALE_W(glyph->atlas_pos) \
            + VIDEO_SCALE_H(glyph->atlas_pos) * atlas->width; \
         if (base_x < 0) { src -= base_x; glyph_width += base_x; base_x = 0; } \
         if (base_y < 0) { src -= base_y * (int)atlas->width; glyph_height += base_y; base_y = 0; } \
         max_width  = width - base_x; \
         max_height = height - base_y; \
         if (max_width <= 0 || max_height <= 0) break; \
         if (glyph_width > max_width) glyph_width = max_width; \
         if (glyph_height > max_height) glyph_height = max_height; \
         out = vid->back + base_y * width + base_x; \
         for (y = 0; y < glyph_height; y++, src += atlas->width, out += width) \
            for (x = 0; x < glyph_width; x++) \
            { \
               unsigned blend = src[x], p, r, g, b; \
               if (!blend) continue; \
               p = out[x]; \
               r = (((p >> 16) & 0xff) * (256 - blend) + vid->font_r * blend) >> 8; \
               g = (((p >> 8) & 0xff) * (256 - blend) + vid->font_g * blend) >> 8; \
               b = ((p & 0xff) * (256 - blend) + vid->font_b * blend) >> 8; \
               out[x] = (r << 16) | (g << 8) | b; \
            } \
      } while (0)
#include "gfx/font_layout.h"
   }
}

/* the menu (RGUI's picture, scaled to the window) over the game, with its alpha */
static void apexos_draw_menu(apexos_video_t *vid)
{
   int i, n;
   unsigned a = (unsigned)(vid->menu_alpha * 256);
   if (!vid->menu_src || !ensure(&vid->menu, &vid->menu_w, &vid->menu_h, vid->back_w, vid->back_h))
      return;
   vid->menu_scaler.in_fmt = vid->menu_rgb32 ? SCALER_FMT_ARGB8888 : SCALER_FMT_RGBA4444;
   video_frame_scale(&vid->menu_scaler, vid->menu, vid->menu_src, vid->menu_scaler.in_fmt,
         vid->back_w, vid->back_h, vid->back_w * 4,
         VIDEO_SCALE_W(vid->menu_dims), VIDEO_SCALE_H(vid->menu_dims),
         VIDEO_SCALE_W(vid->menu_dims) * (vid->menu_rgb32 ? 4 : 2));
   n = vid->back_w * vid->back_h;
   for (i = 0; i < n; i++)
   {
      uint32_t m = vid->menu[i], d = vid->back[i];
      unsigned al = ((m >> 24) * a) >> 8, ia = 255 - al;
      uint32_t r = (((m >> 16) & 0xff) * al + ((d >> 16) & 0xff) * ia) / 255;
      uint32_t g = (((m >> 8) & 0xff) * al + ((d >> 8) & 0xff) * ia) / 255;
      uint32_t b = ((m & 0xff) * al + (d & 0xff) * ia) / 255;
      vid->back[i] = (r << 16) | (g << 8) | b;
   }
}

static bool apexos_gfx_frame(void *data, const void *frame,
      unsigned dims, uint64_t frame_count,
      unsigned pitch, const char *msg, video_frame_info_t *video_info)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   unsigned width  = VIDEO_SCALE_W(dims), height = VIDEO_SCALE_H(dims);
   int ww = apexos.width, wh = apexos.height;
   char title[128];
#ifdef HAVE_MENU
   bool menu_is_alive = (video_info->menu_st_flags & MENU_ST_FLAG_ALIVE) ? true : false;
#endif
   if (ww <= 0 || wh <= 0 || !ensure(&vid->back, &vid->back_w, &vid->back_h, ww, wh))
      return true;

   if (frame && width && height)
   {
      int vx, vy, vw, vh, y;
      vid->vp.full_dims = VIDEO_SCALE_PACK(ww, wh);
      video_driver_update_viewport(&vid->vp, false, vid->keep_aspect, true);
      vx = VIDEO_POS_X(vid->vp.pos);
      vy = VIDEO_POS_Y(vid->vp.pos);
      vw = VIDEO_SCALE_W(vid->vp.dims);
      vh = VIDEO_SCALE_H(vid->vp.dims);
      if (vx < 0) vx = 0;
      if (vy < 0) vy = 0;
      if (vx + vw > ww) vw = ww - vx;
      if (vy + vh > wh) vh = wh - vy;
      /* black bars around the picture */
      for (y = 0; y < wh; y++)
      {
         uint32_t *row = vid->back + y * ww;
         if (y < vy || y >= vy + vh)
            memset(row, 0, ww * 4);
         else
         {
            memset(row, 0, vx * 4);
            memset(row + vx + vw, 0, (ww - vx - vw) * 4);
         }
      }
      if (vw > 0 && vh > 0)
         video_frame_scale(&vid->scaler, vid->back + vy * ww + vx, frame, vid->scaler.in_fmt,
               vw, vh, ww * 4, width, height, pitch);
   }
#ifdef HAVE_MENU
   menu_driver_frame(menu_is_alive, video_info);
   if (vid->menu_active)
      apexos_draw_menu(vid);
#endif
   if (msg)
      apexos_render_msg(vid, msg, video_info->font_msg_pos_x, video_info->font_msg_pos_y);

   title[0] = '\0';
   video_driver_get_window_title(title, sizeof(title));
   {
      extern int apexos_dosbox;
      if (apexos_dosbox && title[0])
         strlcpy(title, "DOSBox", sizeof(title));
   }
   if (title[0])
      ApexWinSetTitle(apexos.win, title);
   ApexWinPresent(apexos.win, vid->back, ww, wh, ww);
   return true;
}

static void apexos_gfx_set_nonblock_state(void *a, bool b, bool c, unsigned d) { }

static bool apexos_gfx_alive(void *data)
{
   apexos_pump();
   return !apexos.quit;
}

static bool apexos_gfx_focus(void *data) { return apexos.focused; }
static bool apexos_gfx_suppress_screensaver(void *data, bool enable) { return false; }
static bool apexos_gfx_has_windowed(void *data) { return true; }
static bool apexos_gfx_set_shader(void *data, enum rarch_shader_type type, const char *path) { return false; }

static void apexos_gfx_viewport_info(void *data, struct video_viewport *vp)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   *vp = vid->vp;
   vp->full_dims = VIDEO_SCALE_PACK(apexos.width, apexos.height);
}

static bool apexos_gfx_read_viewport(void *data, uint8_t *buffer, bool is_idle)
{
   int x, y;
   apexos_video_t *vid = (apexos_video_t*)data;
   if (!vid || !vid->back)
      return false;
   for (y = vid->back_h - 1; y >= 0; y--)
   {
      const uint32_t *row = vid->back + y * vid->back_w;
      for (x = 0; x < vid->back_w; x++)
      {
         *buffer++ = (uint8_t)(row[x]);
         *buffer++ = (uint8_t)(row[x] >> 8);
         *buffer++ = (uint8_t)(row[x] >> 16);
      }
   }
   return true;
}

static void apexos_set_filtering(void *data, unsigned index, bool smooth, bool ctx_scaling)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   vid->scaler.scaler_type = smooth ? SCALER_TYPE_BILINEAR : SCALER_TYPE_POINT;
}

static void apexos_apply_state_changes(void *data) { }

static void apexos_set_texture_frame(void *data, const void *frame, bool rgb32, unsigned dims, float alpha)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   vid->menu_src   = frame;
   vid->menu_rgb32 = rgb32;
   vid->menu_dims  = dims;
   vid->menu_alpha = alpha;
}

static void apexos_set_texture_enable(void *data, bool state, bool full_screen)
{
   apexos_video_t *vid = (apexos_video_t*)data;
   vid->menu_active = state;
   vid->menu_full   = full_screen;
}

static void apexos_show_mouse(void *data, bool state) { }

static void apexos_grab_mouse_toggle(void *data)
{
   apexos.captured = !apexos.captured;
   ApexWinCaptureMouse(apexos.win, apexos.captured);
}

static uint32_t apexos_get_flags(void *data)
{
   uint32_t flags = 0;
   BIT32_SET(flags, GFX_CTX_FLAGS_SCREENSHOTS_SUPPORTED);
   return flags;
}

static void apexos_set_video_mode(void *data, unsigned dims, bool fullscreen)
{
   ApexWinSetFullscreen(apexos.win, fullscreen);
}

static const video_poke_interface_t apexos_poke_interface = {
   apexos_get_flags,
   NULL, /* load_texture */
   NULL, /* unload_texture */
   apexos_set_video_mode,
   NULL, /* get_refresh_rate */
   apexos_set_filtering,
   NULL, /* get_video_output_size */
   NULL, /* get_video_output_prev */
   NULL, /* get_video_output_next */
   NULL, /* get_current_framebuffer */
   NULL, /* get_proc_address */
   NULL, /* set_aspect_ratio */
   apexos_apply_state_changes,
   apexos_set_texture_frame,
   apexos_set_texture_enable,
   NULL, /* set_osd_msg */
   apexos_show_mouse,
   apexos_grab_mouse_toggle,
   NULL, /* get_current_shader */
   NULL, /* get_current_software_framebuffer */
   NULL, /* get_hw_render_interface */
   NULL, /* set_hdr_menu_nits */
   NULL, /* set_hdr_paper_white_nits */
   NULL, /* set_hdr_expand_gamut */
   NULL, /* set_hdr_scanlines */
   NULL  /* set_hdr_subpixel_layout */
};

static void apexos_get_poke_interface(void *data, const video_poke_interface_t **iface)
{
   *iface = &apexos_poke_interface;
}

video_driver_t video_apexos = {
   apexos_gfx_init,
   apexos_gfx_frame,
   apexos_gfx_set_nonblock_state,
   apexos_gfx_alive,
   apexos_gfx_focus,
   apexos_gfx_suppress_screensaver,
   apexos_gfx_has_windowed,
   apexos_gfx_set_shader,
   apexos_gfx_free,
   "apexos",
   NULL, /* set_viewport */
   NULL, /* set_rotation */
   apexos_gfx_viewport_info,
   apexos_gfx_read_viewport,
#ifdef HAVE_OVERLAY
   NULL, /* get_overlay_interface */
#endif
   apexos_get_poke_interface,
   NULL, /* wrap_type_to_enum */
   NULL, /* shader_load_begin */
   NULL, /* shader_load_step */
#ifdef HAVE_GFX_WIDGETS
   NULL  /* gfx_widgets_enabled */
#endif
};
