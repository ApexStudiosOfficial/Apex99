# Steam on ApexOS: the plan (Milestone 39 onwards)

Goal: the latest Steam client (64-bit only since December 2025) and its games on ApexOS x86-64,
using Wine (https://gitlab.winehq.org/wine/wine, mirrored at github.com/wine-mirror/wine; LGPL).

## Why this route

Wine is two halves:

- the **Windows side** (PE DLLs: ntdll, kernel32, user32, gdi32, ... - hundreds of them), which
  talks to the system only through NT system calls;
- the **Unix side** (ntdll.so, win32u.so, the display/sound drivers and the unixlibs of bcrypt,
  secur32, winevulkan...) plus **wineserver** (processes, handles, waits, the registry, windows,
  message queues, hooks...), written for Linux.

Writing the Unix side and wineserver again for ApexOS would be most of Wine (win32u alone is about
100,000 lines). So ApexOS runs Wine's Unix side *as it is*, on a Linux compatibility layer, like
WSL1 does: **px64**, the 64-bit counterpart of the POSIX subsystem (kernel/px), giving 64-bit Linux
programs built against musl their system calls. Only two Wine parts are ApexOS's own:

- **winapex.drv**: the display driver (the role winex11.drv plays on Linux): window surfaces drawn
  through ApexWin (the API ported programs such as Bochs already use), input, the clipboard,
  display modes, and OpenGL/Vulkan through ApexOS's GL;
- the sound driver (or ALSA/OSS emulation).

Everything in ApexOS runs in ring 0. 64-bit Linux code there must not use the red zone, so the
musl, Wine and wineserver builds for ApexOS use `-mno-red-zone` (Windows x64 code has no red zone).

## Stages (each its own testable build)

0. **Memory**: a 64-bit space also gets 4 GB - 128 TB (kernel/mm, MmMapPage64 and friends:
   done); RAM above 1.5 GB for program pages; demand-zero pages.
1. **px64 core**: 64-bit ELF processes in their own space, `syscall` entry, the basic calls;
   musl built for x86-64 (`-mno-red-zone`); a static hello world.
2. **px64 for Wine**: dynamic ELF (musl's ld.so as PT_INTERP), mmap/mprotect/munmap with
   MAP_FIXED/shared/file mappings, threads with TLS (arch_prctl FS and GS), signals (sigaction,
   sigaltstack, SIGSEGV/SIGILL/SIGFPE from faults with a ucontext, tgkill, rt_sigreturn),
   futex, pipes, Unix domain sockets with SCM_RIGHTS, poll/epoll, fork+exec for wineserver
   (or wineserver started by ApexOS), /proc/self/exe and friends.
3. **Wine console**: wineserver and `wine cmd`/hello world; the Wine prefix (C:\Windows, the
   registry) prepared by `wineboot` at install time.
4. **winapex.drv**: Windows programs' windows on the ApexOS desktop (Notepad, Wine's own
   programs), keyboard and mouse, fonts (FreeType built for px64).
5. **Networking and TLS**: sockets for Wine's ws2_32/afd, gnutls or BearSSL for schannel/bcrypt.
6. **SteamSetup.exe**, then steam.exe's self-update.
7. **steamwebhelper (Chromium/CEF)**: started with software rendering first; the login window.
8. **Games**: OpenGL/Vulkan through the display driver, D3D through WineD3D or DXVK, sound,
   controllers.
9. **ApexOS integration**: Start menu, tray, steam:// links, game shortcuts.

## Status

- Stages 0-3 work (Milestone 39 in progress): Wine 11.22 runs `cmd /c echo` on ApexOS x86-64 -
  wineserver, wineboot, services, winedevice, plugplay, svchost and cmd all start, talk to each
  other and end cleanly (QEMU, about 40 s under TCG).
- px64 now has: processes made by clone(CLONE_VM | CLONE_VFORK) + execve (musl's posix_spawn) and
  wait4 with zombies and SIGCHLD; signals (delivery after system calls and at clock ticks, faults
  as SIGSEGV/SIGILL/SIGFPE/SIGBUS/SIGTRAP with a ucontext, sigaltstack, rt_sigreturn, SA_RESTART,
  kill/tgkill between processes); wait queues under every blocking call; AF_UNIX sockets with
  SCM_RIGHTS, socketpair, bind/listen/accept/connect; epoll; poll/select on everything;
  memfd_create objects shared between processes by MAP_SHARED; eventfd; PROT_NONE that keeps
  page contents; symbolic links (files holding "!<symlink>" and the target); names with
  characters Windows can't store kept as U+F000+c; /lib, /usr, /bin, /etc under
  \SystemRoot\PX64 (the disc carries musl's ld-musl-x86_64.so.1 there); /proc/self/fd.
- Each space's last 2 MB below 2 GB is now its own (Wine's KUSER_SHARED_DATA is at 0x7FFE0000);
  Windows programs' shared stacks stay below MM_SHARED_END.
- Wine's Unix side is built with ports/wine/apexos.patch: posix_spawn instead of fork (px64 has no
  fork), and wineserver "daemonizes" with px64's call 1000 (the parent's waitpid sees it end).
- Stage 4 has started: wineapex.drv, Wine's display driver for ApexOS (ports/wine/apexos.patch),
  puts each Windows top-level window in an ApexOS host window (apexwin/hostwin.c: frameless shell
  windows the program places and draws, with px64 calls 1100-1107 for creating, placing, showing,
  drawing and input). Wine's Notepad runs on the ApexOS desktop: its window, menus, typing and the
  mouse work, and text is drawn by FreeType 2.13.3 (ext/freetype, tools/mkfreetype.sh, shipped as
  \SystemRoot\PX64\lib\libfreetype.so.6) with Wine's own fonts.
- Known: explorer.exe sometimes faults at start (a NULL read; not found yet); no mouse cursor
  shapes, clipboard, window icons or ApexOS-drawn frames yet; Wine draws its own title bars.
- Next: the explorer fault, then AF_INET sockets for ws2_32 (stage 5).
- Size: Wine's DLLs are about 250 MB stripped, so Wine will ship on its own disc/zip, not in the
  edition ISOs. A prefix made by wineboot is about 230 MB.

## Trying it

    tools/mkwinetree.sh OUT/wine ~/wine-inst/usr/local ~/wine-px64      # the tree, APEXWINE.EXE on top
    (a prefix from `wine wineboot` on the host, as OUT/wine/prefix, .update-timestamp "disable")
    mkdir -p OUT/ApexOS/Temp; tools/mkfat32.py data.img 1024 OUT WINEDATA
    boot the x86-64 disc with data.img as the first hard disk (C:), then Run:
    C:\wine\APEXWINE.EXE cmd /c echo hello        (standard output goes to the debug log)

## Building Wine

- Windows side: llvm-mingw (github.com/mstorsjo/llvm-mingw, release 20261117) as the PE cross
  compiler; Ubuntu's clang 18 crashes on msvcrt's cpp.c.
- flex 2.6.4 built into ~/tools/inst (Wine's tools need it).
- Unix side for ApexOS: tools/px64cc.sh (clang --target=x86_64-linux-musl -mno-red-zone against the
  px64 sysroot, which tools/mkpx64rt.sh fills with musl, Linux UAPI headers, compiler-rt builtins as
  libgcc.a and LLVM libunwind).
