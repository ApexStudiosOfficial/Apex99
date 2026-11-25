# libretro cores for RetroArch on ApexOS

Unmodified source of the six emulator cores on the Apex Games disc, built by
`tools/mkcores.sh` (clang, i686, position-independent, linked with `ld -shared`
against nothing but compiler-rt; libc comes from RetroArch.exe at load time).
Only the files the builds use are kept.

| Folder | Systems | Upstream | Commit | Licence |
|---|---|---|---|---|
| fceumm | NES / Famicom | https://github.com/libretro/libretro-fceumm | ac0d00a | GPL v2 (Copying) |
| snes9x2005 | SNES / Super Famicom | https://github.com/libretro/snes9x2005 | a79dfe9 | Snes9x licence, non-commercial (copyright) |
| genesis_plus_gx | Genesis / Mega Drive, Master System, Game Gear, Sega CD | https://github.com/libretro/Genesis-Plus-GX | 60bee4c | non-commercial (LICENSE.txt) |
| mgba | Game Boy, Game Boy Color, Game Boy Advance | https://github.com/libretro/mgba | 7a12d6d | MPL 2.0 (LICENSE) |
| pcsx_rearmed | PlayStation | https://github.com/libretro/pcsx_rearmed | c881679 | GPL v2 (COPYING) |
| dosbox-pure | MS-DOS PCs (installed on its own, as DOSBox) | https://github.com/schellingb/dosbox-pure | 1.0-preview6 | GPL v2 (LICENSE) |

`info/` holds each core's `.info` file from
https://github.com/libretro/libretro-core-info, which RetroArch reads for the core's
name, supported file types and BIOS files.

PCSX ReARMed is built with its interpreter (DYNAREC=0) and without physical CD-ROM
access. Snes9x 2005 and Genesis Plus GX may not be sold; the Apex Games disc is free.

DOSBox Pure is C++: `PXCXX=1` has `tools/pxcc.sh` link LLVM's libc++, libc++abi and
libunwind (build/px/sysroot) into it, and its exceptions unwind through
`dl_iterate_phdr` in sdk/px/dl.c. It is built with its interpreter CPU cores
(DISABLE_DYNAREC). Its `.info` file is its own (dosbox_pure_libretro.info). Apex Games
installs it as DOSBox: RetroArch.exe copied as DOSBox.exe, which starts that core.
