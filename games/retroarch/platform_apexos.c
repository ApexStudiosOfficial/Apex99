/*  RetroArch - A frontend for libretro.
 *  ApexOS frontend driver: where things go. The program and its cores, core
 *  information and assets are in its folder (C:\Program Files\RetroArch); settings,
 *  saves and the rest are in the user's folder, C:\Users\<name>\RetroArch.
 *
 *  RetroArch is free software: you can redistribute it and/or modify it under the terms
 *  of the GNU General Public License as published by the Free Software Found-
 *  ation, either version 3 of the License, or (at your option) any later version.
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>
#include <sys/stat.h>
#include <string/stdstring.h>
#include <file/file_path.h>
#include <lists/file_list.h>

#include "frontend/frontend_driver.h"
#include "defaults.h"
#include "paths.h"
#include "file_path_special.h"
#include "verbosity.h"
#include "msg_hash.h"
#ifdef HAVE_MENU
#include "menu/menu_entries.h"
#endif

static void join(char *out, size_t size, const char *a, const char *b)
{
   fill_pathname_join(out, a, b, size);
}

static void frontend_apexos_get_env(int *argc, char *argv[], void *data, void *params_data)
{
   char app[PATH_MAX], user[PATH_MAX];
   const char *home = getenv("HOME");
   ssize_t n = readlink("/proc/self/exe", app, sizeof(app) - 1);
   if (n < 0)
      n = 0;
   app[n] = '\0';
   {
      char *slash = strrchr(app, '/');
      if (slash)
         *slash = '\0';
   }
   snprintf(user, sizeof(user), "%s/RetroArch", home && *home ? home : "/c/ApexOS/Temp");
   mkdir(user, 0755);

   join(g_defaults.dirs[DEFAULT_DIR_CORE],       sizeof(g_defaults.dirs[0]), app, "cores");
   join(g_defaults.dirs[DEFAULT_DIR_CORE_INFO],  sizeof(g_defaults.dirs[0]), app, "info");
   join(g_defaults.dirs[DEFAULT_DIR_ASSETS],     sizeof(g_defaults.dirs[0]), app, "assets");
   join(g_defaults.dirs[DEFAULT_DIR_AUTOCONFIG], sizeof(g_defaults.dirs[0]), app, "autoconfig");
   join(g_defaults.dirs[DEFAULT_DIR_DATABASE],   sizeof(g_defaults.dirs[0]), app, "database");
   join(g_defaults.dirs[DEFAULT_DIR_SHADER],     sizeof(g_defaults.dirs[0]), app, "shaders");

   strlcpy(g_defaults.dirs[DEFAULT_DIR_MENU_CONFIG], user, sizeof(g_defaults.dirs[0]));
   join(g_defaults.path_config, sizeof(g_defaults.path_config), user, FILE_PATH_MAIN_CONFIG);
   join(g_defaults.dirs[DEFAULT_DIR_REMAP],          sizeof(g_defaults.dirs[0]), user, "remaps");
   join(g_defaults.dirs[DEFAULT_DIR_PLAYLIST],       sizeof(g_defaults.dirs[0]), user, "playlists");
   join(g_defaults.dirs[DEFAULT_DIR_CONTENT_HISTORY], sizeof(g_defaults.dirs[0]), user, "playlists");
   join(g_defaults.dirs[DEFAULT_DIR_CONTENT_FAVORITES], sizeof(g_defaults.dirs[0]), user, "playlists");
   join(g_defaults.dirs[DEFAULT_DIR_SRAM],           sizeof(g_defaults.dirs[0]), user, "saves");
   join(g_defaults.dirs[DEFAULT_DIR_SAVESTATE],      sizeof(g_defaults.dirs[0]), user, "states");
   join(g_defaults.dirs[DEFAULT_DIR_SYSTEM],         sizeof(g_defaults.dirs[0]), user, "system");
   join(g_defaults.dirs[DEFAULT_DIR_SCREENSHOT],     sizeof(g_defaults.dirs[0]), user, "screenshots");
   join(g_defaults.dirs[DEFAULT_DIR_CHEATS],         sizeof(g_defaults.dirs[0]), user, "cheats");
   join(g_defaults.dirs[DEFAULT_DIR_THUMBNAILS],     sizeof(g_defaults.dirs[0]), user, "thumbnails");
   join(g_defaults.dirs[DEFAULT_DIR_LOGS],           sizeof(g_defaults.dirs[0]), user, "logs");
   join(g_defaults.dirs[DEFAULT_DIR_CACHE],          sizeof(g_defaults.dirs[0]), user, "cache");
   join(g_defaults.dirs[DEFAULT_DIR_CORE_ASSETS],    sizeof(g_defaults.dirs[0]), user, "downloads");
   join(g_defaults.dirs[DEFAULT_DIR_RECORD_OUTPUT],  sizeof(g_defaults.dirs[0]), user, "recordings");
   join(g_defaults.dirs[DEFAULT_DIR_RECORD_CONFIG],  sizeof(g_defaults.dirs[0]), user, "recordings");
   /* games are looked for from the drives (/c, /d...) */
   strlcpy(g_defaults.dirs[DEFAULT_DIR_MENU_CONTENT], "/", sizeof(g_defaults.dirs[0]));
#ifndef IS_SALAMANDER
   dir_check_defaults("custom.ini");
#endif
}

/* The DOSBox program Apex Games installs is this same program under the name
   DOSBox.exe, next to cores/dosbox_pure_libretro.so: started under that name
   without a core of its own (-L), it runs that core - with the file it was given,
   or with none, which is DOSBox Pure's own start menu. */
int apexos_dosbox;   /* started as DOSBox.exe: the window is DOSBox's */

char **apexos_main_args(int *argc, char **argv)
{
   static char core[PATH_MAX];
   static char *args[64];
   char app[PATH_MAX];
   const char *name;
   int i, n;
   ssize_t len = readlink("/proc/self/exe", app, sizeof(app) - 1);
   if (len <= 0)
      return argv;
   app[len] = '\0';
   name = strrchr(app, '/');
   name = name ? name + 1 : app;
   if (strcasecmp(name, "dosbox.exe") || *argc > 60)
      return argv;
   apexos_dosbox = 1;
   for (i = 1; i < *argc; i++)
      if (!strcmp(argv[i], "-L") || !strncmp(argv[i], "--libretro", 10) || !strcmp(argv[i], "--menu"))
         return argv;
   *(char *)name = '\0';
   snprintf(core, sizeof(core), "%scores/dosbox_pure_libretro.so", app);
   n = 0;
   args[n++] = argv[0];
   args[n++] = "-L";
   args[n++] = core;
   for (i = 1; i < *argc; i++)
      args[n++] = argv[i];
   args[n] = NULL;
   *argc = n;
   return args;
}

static void frontend_apexos_init(void *data) { }
static void frontend_apexos_shutdown(bool unused) { }
static enum frontend_architecture frontend_apexos_get_arch(void) { return FRONTEND_ARCH_X86; }

static void frontend_apexos_get_name(char *s, size_t len) { strlcpy(s, "ApexOS", len); }

static size_t frontend_apexos_get_os(char *s, size_t len, int *major, int *minor)
{
   *major = 0;
   *minor = 14;
   return strlcpy(s, "ApexOS", len);
}

/* the drives, for the file browser's top level */
static int frontend_apexos_parse_drive_list(void *data, bool load_content)
{
#ifdef HAVE_MENU
   file_list_t *list = (file_list_t*)data;
   enum msg_hash_enums enum_idx = load_content
      ? MENU_ENUM_LABEL_FILE_DETECT_CORE_LIST_PUSH_DIR
      : MENU_ENUM_LABEL_FILE_BROWSER_DIRECTORY;
   char d;
   for (d = 'a'; d <= 'z'; d++)
   {
      char path[4] = { '/', d, '/', 0 };
      struct stat st;
      if (stat(path, &st) == 0)
         menu_entries_append(list, path, "", enum_idx, FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
   {
      const char *home = getenv("HOME");
      if (home && *home)
         menu_entries_append(list, home, msg_hash_to_str(MSG_APPLICATION_DIR), enum_idx,
               FILE_TYPE_DIRECTORY, 0, 0, NULL);
   }
#endif
   return 0;
}

frontend_ctx_driver_t frontend_ctx_apexos = {
   frontend_apexos_get_env,         /* environment_get */
   frontend_apexos_init,            /* init */
   NULL,                            /* deinit */
   NULL,                            /* exitspawn */
   NULL,                            /* process_args */
   NULL,                            /* exec */
   NULL,                            /* set_fork */
   frontend_apexos_shutdown,        /* shutdown */
   frontend_apexos_get_name,        /* get_name */
   frontend_apexos_get_os,          /* get_os */
   NULL,                            /* content_loaded */
   frontend_apexos_get_arch,        /* get_architecture */
   NULL,                            /* get_powerstate */
   frontend_apexos_parse_drive_list,/* parse_drive_list */
   NULL,                            /* install_signal_handler */
   NULL,                            /* get_sighandler_state */
   NULL,                            /* set_sighandler_state */
   NULL,                            /* destroy_sighandler_state */
   NULL,                            /* attach_console */
   NULL,                            /* detach_console */
   NULL,                            /* get_lakka_version */
   NULL,                            /* set_screen_brightness */
   NULL,                            /* set_sustained_performance_mode */
   NULL,                            /* get_cpu_model_name */
   NULL,                            /* get_user_language */
   NULL,                            /* is_narrator_running */
   NULL,                            /* accessibility_speak */
   NULL,                            /* set_gamemode */
   NULL,                            /* get_display_type */
   "apexos",                        /* ident */
   NULL                             /* get_video_driver */
};
