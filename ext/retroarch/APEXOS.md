# RetroArch for ApexOS

The parts of RetroArch 1.22.2 (https://github.com/libretro/RetroArch, commit
04890bb, GPL v3, see COPYING) that the ApexOS build compiles. The ApexOS frontend,
video, input and audio drivers and the build file are in `games/retroarch`.

Changes to the upstream files, all marked `HAVE_APEXOS` except the last:

- frontend/frontend_driver.[ch], gfx/video_driver.[ch], input/input_driver.[ch],
  audio/audio_driver.[ch]: the apexos drivers are registered.
- configuration.c: "apexos" is the default audio, video and input driver.
- libretro-common/audio/audio_mixer.c: an atomic is no longer initialised with `= 0`,
  which clang rejects for `_Atomic` types.
