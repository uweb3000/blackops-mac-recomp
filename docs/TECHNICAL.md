# How the port works

Base: Steam version 1.19 (build 130363) of Aspyr's Mac release, the single-player program
`CoDBlackOps.app/Contents/AppCoDSP.app/Contents/MacOS/AppCoDSP` (i386 Mach-O, SHA-256
`805c70f74b5e5e6d21990094728b623185ef9fca59fd8db7a142562086e4b43f`).

## Build pipeline

1. `make gen` translates the game's i386 code to C with Recomp-Framework's `mac32` translator (`recomp32.py`), one C
   function per game function, into `gen/` (about 30 s). The game's program is mostly stripped, so the function
   starts come from `game/starts.txt` (collected with `make starts`, `tools/find_starts.py`).
2. `make app` compiles the generated C together with the framework's runtime, this project's runtime parts in
   `game/` and FFmpeg into `build/BlackOpsSP`, a native arm64 program.
3. `install.sh` puts it in place of Steam's launcher `CoDBlackOps.app/Contents/MacOS/CoDBlackOps`. Steam starts that
   file with `-appid 214630` when you press Play. The port finds the game next to itself, walking up from its own
   folder to `CoDBlackOps.app/Contents/AppCoDSP.app`, checks the program's SHA-256 and loads its data from the Steam
   folder. Arguments that start with `-` are treated as an app launch: the log goes to
   `~/Library/Logs/BlackOps-recomp.log`.

## Start-up

Aspyr kept the Windows program with its `WinMain` and put a Win32 emulation (windows, messages, `VirtualAlloc`,
`Sleep`, `GetProcAddress`) and a Direct3D 9 to OpenGL layer underneath. The runtime owns the window and the OpenGL
context and calls the game in two places (`game/game32.c`):

| Entry point | What it does |
|---|---|
| `game32_start` | replays `main` (signals, Aspyr's bundle, Carbon handlers, paths, command line) and `WinMain` up to its message loop, including `Com_Init` |
| `game32_frame` | one pass of the message loop: `Com_Frame` and the calls around it, as in the original |

Functions replaced natively (`game/hle.txt`, implemented as `H_<name>` in `game/game32.c`):

| Function | Why |
|---|---|
| system requirements check | measures the CPU through IOKit, takes Apple silicon for a slow PowerPC and asks for QuickTime; it only warns, so it is skipped |
| EULA dialog | shows Aspyr's licence window from a nib the runtime cannot show and quits until it is accepted; skipped (the licence comes with the Steam purchase) |
| `Com_OutOfMemory` | reports file and line to the log |
| online service sleep | the online layer sleeps 20 ms every frame; on the main thread that is skipped, which would otherwise cap the frame rate |
| `Dvar_RegisterEnum` | the default video mode (`r_mode`) is the screen's native size instead of the smallest mode |
| profile check | "Resume" in the campaign menu appears after a key press on the title screen |

## Runtime parts in this project (`game/`)

| File | Contents |
|---|---|
| `rt_carbon.c` | Carbon and Toolbox: Multiprocessing Services tasks and semaphores, asynchronous fork reads for the fast files, files and folders, stand-ins for menus and QuickTime |
| `rt_objc.c` | Objective-C bridge: messages to Foundation objects go to the real Foundation classes through libffi; autorelease pools; the save folder |
| `rt_agl.c` | AGL on the runtime's one OpenGL context |
| `rt_al.c` | OpenAL (29 functions including Apple's `alBufferDataStatic`) and `AudioConverter` (MS-ADPCM to PCM) on macOS's frameworks |
| `rt_cxx.c` | libc++ (`std::__1::basic_string`, `new`/`delete`) for the game's C++ code |

## Changes to Recomp-Framework (`patches/recomp-framework.patch`)

`install.sh` clones the framework at commit `7e2b6e3` and applies the patch. It contains:

- **Translator:** `pushal`/`popal`, `fsincos`, `fiadd`, `fnclex`, MMX pack and unpack instructions, SSE2 instructions for
  doubles and 64-bit integers, non-temporal stores and prefetch hints. `tools/macho.py` applies the data bindings of
  `LC_DYLD_INFO` (RTTI vtables, `__cxa_pure_virtual`, CFString class pointers); without them every `dynamic_cast`
  failed.
- **Runtime:** FSSpec support, `CFStringAppendFormatAndArguments`, the game's own symbols for
  `CFBundleGetFunctionPointerForName`, page-aligned `mmap` for `VirtualAlloc`, zeroed large heap blocks as on macOS,
  `ISteamApps::BIsSubscribedApp`, complete `BinkGetRealtime`.
- **Input:** modifier keys reach the game as Carbon modifier-changed events (`keyb/4`), so Shift and Control can be
  bound.
- **Display:** fullscreen at the panel's native pixels on Retina displays, and an optional performance overlay.
- **GL thread** (`glq.c`, `glq.h`): the game's render thread records its OpenGL calls and a thread of its own makes
  them, so the game and the driver work in parallel. `RT32_GLTHREAD=0` turns it off.
- **Install and diagnostics:** the game is found next to the program (Steam's folder, wherever its library is);
  `debug.txt` in the save folder sets diagnostic switches for a game started from Steam; the previous log is kept;
  `stall.c` (`RT32_STALL_MS`) reports where the render thread, the main thread and the GL thread were when a frame
  was late.

## Diagnostics

Put one `NAME=value` per line in `~/Library/Application Support/BlackOps-recomp/debug.txt` (`#` starts a comment);
the port reads it at start-up. Useful switches:

| Switch | Effect |
|---|---|
| `RT32_PERF=1` | performance statistics in the log, slow frames (`[hitch]`) with what they spent their time on, slow OpenGL calls (`[slowcall]`) |
| `RT32_HITCH_MS=<ms>` | frames slower than this are logged as hitches (default 50) |
| `RT32_STALL_MS=<ms>` | when no frame comes for this long, samples the stacks of the render, main and GL threads and logs where they were |
| `RT32_HUD=1` | performance overlay from the start (it can also be toggled in game) |
| `RT32_GLTHREAD=0` | OpenGL calls on the render thread itself |

## Short stutters

With `RT32_STALL_MS` the stutters that remain in play show the GL thread waiting for Apple's Metal compiler
(`-[MTLCompiler compileFunctionRequestInternal:…]` under `GLDContextRec::loadCurrentPipelinePrograms`): Apple's
OpenGL-on-Metal compiles a program's pipeline the first time it is drawn, and the same programs are compiled again
in the next session. The render thread and the game's main thread only wait during these stutters.
