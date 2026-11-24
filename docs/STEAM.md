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

- Stage 0 and 1 done (Milestone 39 work in progress): px64 runs a static musl program in ring 3 with
  threads, a 64 GB reservation, pipes and files (tested in QEMU).
- Wine 11.22's Unix side builds for px64: `tools/px64cc.sh` as CC, `--host=x86_64-linux-musl`,
  `--with-wine-tools=<a host Wine build>`; ntdll.so, win32u.so, wineserver and the loader link.
- Next for px64 (in this order): FHS paths (/lib, /usr, /bin, /etc under C:\ApexOS\px64), signals
  with SA_SIGINFO/ucontext/sigaltstack/rt_sigreturn and tgkill, AF_UNIX sockets with SCM_RIGHTS
  and socketpair, epoll, shared file mappings and memfd (wineserver's shared memory), fork (copying
  the space) + execve + wait4, then AF_INET for ws2_32.
- Wine is run without wine-preloader; wineserver is started by ApexOS (`-f -p`) so Wine needn't fork
  it.
- Size: Wine's DLLs are hundreds of MB, so Wine will ship on its own disc/zip, not in the edition ISOs.

## Building Wine

- Windows side: llvm-mingw (github.com/mstorsjo/llvm-mingw, release 20261117) as the PE cross
  compiler; Ubuntu's clang 18 crashes on msvcrt's cpp.c.
- flex 2.6.4 built into ~/tools/inst (Wine's tools need it).
- Unix side for ApexOS: tools/px64cc.sh (clang --target=x86_64-linux-musl -mno-red-zone against the
  px64 sysroot, which tools/mkpx64rt.sh fills with musl, Linux UAPI headers, compiler-rt builtins as
  libgcc.a and LLVM libunwind).
