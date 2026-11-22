# UZDoom for ApexOS

UZDoom (https://github.com/UZDoom/UZDoom, commit 62afe5f, version 5.1.0-pre; GPL v3,
see LICENSE) without its git history, prebuilt Windows libraries (`bin`), `unused`, the
logo sources, the Vulkan library's sources and asmjit (the script JIT is 64-bit only).
`tools/mkuzdoom.sh` builds it; its ApexOS platform layer is `games/uzdoom/port`.

ApexOS is a 32-bit system without OpenGL 3 or Vulkan, so UZDoom runs its software
renderer in true colour into a frame buffer drawn by the processor
(`games/uzdoom/port/apexos_video.cpp`), with its own sound mixer
(`apexos_sound.cpp`) and a ZWidget backend for the game picker and error window
(`zwidget_apexos.cpp`).

Changes to the upstream files, all under `APEXOS` (defined by the build) unless noted:

- `src/CMakeLists.txt`: an ApexOS platform (the sources in `APEXOS_PORT_DIR`), no SDL,
  libvpx optional, the OpenGL renderer's sources left out.
- `libraries/ZWidget/CMakeLists.txt`: no D-Bus or SDL.
- `libraries/ZMusic/thirdparty/fluidsynth`: `utils/posix_glibstubs.[ch]` (new) stand in
  for glib with POSIX threads; `config.h` defines `HAVE_WINDOWS_H` only on Windows.
- `src/common/cutscenes/movieplayer.cpp`, `src/common/textures/animtexture.cpp`: VP8/VP9
  movies only with libvpx (`USE_LIBVPX`).
- `src/common/console/c_cvars.h`: a C cast instead of `reinterpret_cast` for the CVAR
  callback, which musl's `NULL` (`nullptr` in C++) needs. Not conditional.
- `src/common/engine/i_interface.cpp`, `src/playsim/p_effect.h`,
  `src/common/models/bonecomponents.h`: the 64-bit-only size checks are skipped.
- `src/d_main.cpp`: `vid_rendermode` is always 1 (software, true colour); the ZWidget
  backend comes from the platform.
- `src/common/rendering/hwrenderer/data/flatvertices.h`: a smaller flat vertex buffer.
- `src/gameconfigfile.cpp`: game files are looked for next to UZDoom.exe and in
  `C:\Users\<name>\UZDoom` (and its `wads` folder).
- `src/common/audio/sound/i_sound.cpp`: the ApexOS sound renderer.
