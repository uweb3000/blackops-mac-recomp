# blackops-mac-recomp

Run the Mac version of **Call of Duty: Black Ops** (Aspyr, 2014, sold on Steam as "Call of Duty: Black Ops - OSX" or "Call of Duty: Black Ops - Mac Edition")
natively on Apple Silicon Macs.

The Mac release is a 32-bit Intel program, and macOS has not run 32-bit programs since 10.15. This project
translates the game's own program into C with a static recompiler and builds it again as a native arm64 app, so the
game runs on current macOS without an emulator or virtual machine. You start it from Steam with **Play**, as before.

**Bring your own game.** This repository contains no game files and no translated game code. `install.sh` builds the
port on your Mac from the copy of the game you own on Steam.

## Status

- The single-player campaign runs with sound, music and the Bink videos. Played so far: the first missions (Cuba,
  Vorkuta); later missions have not been tested yet.
- Mouse and keyboard work, including binding Shift and Control in the controls menu. Steam's overlay works.
- Fullscreen at the display's native resolution, including Retina displays. The game is marked as a game for macOS
  Game Mode.
- Tested on an M1 Pro with macOS 27.3.

## Known limitations

- **Single player only.** Multiplayer and Zombies are a separate Steam app and are not part of this port.
- **Short stutters** can happen when the game draws something for the first time in a session (for example when a
  new part of a level comes into view): Apple's OpenGL-on-Metal driver then compiles shaders, and macOS does not
  keep that work between sessions. This is in the operating system, not in the port.
- Only Steam version 1.19 (build 130363) is supported; `install.sh` checks this.

## Requirements

- A Mac with Apple silicon (M1 or later)
- "Call of Duty: Black Ops - OSX" installed in Steam
- Apple's Command Line Tools: `xcode-select --install`
- [Homebrew](https://brew.sh) with FFmpeg (for the game's videos) and pkg-config: `brew install ffmpeg pkg-config`

## Install

```bash
git clone https://github.com/uweb3000/blackops-mac-recomp.git
cd blackops-mac-recomp
./install.sh
```

The first run takes a minute or two: it downloads Recomp-Framework and two Python packages, translates the game and
builds the port. Then start the game with **Play** in Steam. The step-by-step guide is in
[docs/INSTALL.md](docs/INSTALL.md).

`install.sh` changes one file in the game's Steam folder: Steam's launcher
`CoDBlackOps.app/Contents/MacOS/CoDBlackOps`. The port takes its place and the original stays next to it as
`CoDBlackOps.original`. Saves and settings are kept in `~/Library/Application Support/BlackOps-recomp`.

Run `./install.sh` again after Steam verified or updated the game's files (Steam then restores its launcher), and
after `brew upgrade` gave FFmpeg a new major version (the game does not start until the port is rebuilt).

## Uninstall

```bash
./install.sh --uninstall
```

This puts Steam's launcher back. Steam's "Verify integrity of game files" does the same.

## How it works

The game's program is translated function by function from i386 machine code to C by
[Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework)'s `mac32` target, and compiled for
arm64. A runtime takes the place of the parts of 32-bit macOS that no longer exist: Carbon, the old OpenGL
interfaces, OpenAL, QuickTime and Bink video (decoded with FFmpeg), the Objective-C calls of Aspyr's Mac layer and
Steam. This repository adds what Black Ops needs on top of the framework. See
[docs/TECHNICAL.md](docs/TECHNICAL.md) for details.

| Path | Contents |
|---|---|
| `install.sh` | checks, build and install |
| `game/` | the game's start-up and entry points, functions replaced natively, and the runtime parts specific to this game (OpenAL, Carbon tasks and files, AGL, the Objective-C bridge, libc++) |
| `patches/recomp-framework.patch` | changes to Recomp-Framework (translator and runtime) |
| `tools/` | helpers for working on the port (function starts, disassembler) |

## Troubleshooting

- The log of the last session is `~/Library/Logs/BlackOps-recomp.log`, the one before it
  `BlackOps-recomp.prev.log`.
- For performance and stutter diagnostics, create `~/Library/Application Support/BlackOps-recomp/debug.txt` with
  these lines and start the game; delete the file to switch them off again:

  ```
  RT32_PERF=1
  RT32_HITCH_MS=40
  RT32_STALL_MS=60
  ```

## Credits

- [Recomp-Framework](https://github.com/NightSightProductions/Recomp-Framework) by NightSightProductions and its
  contributors (MIT): the static recompiler and the 32-bit Mac runtime this port is built on. `install.sh` downloads
  it at commit `7e2b6e3`, and `patches/recomp-framework.patch` holds this port's changes to it.
- [Capstone](https://www.capstone-engine.org) and [LIEF](https://lief.re): disassembly and Mach-O parsing in the
  translator's tools.
- [FFmpeg](https://ffmpeg.org): decodes the game's Bink videos (installed with Homebrew).
- Developed together with [Claude Code](https://claude.com/claude-code) (Anthropic), credited as co-author in the
  commits.

## Legal

This is an unofficial fan project. It is not affiliated with or endorsed by Activision, Aspyr, Treyarch or Valve.
Call of Duty and Black Ops are trademarks of Activision Publishing, Inc. You need your own copy of the game from
Steam; the project does not distribute any part of it.

The code in this repository is under the [MIT License](LICENSE). It builds on Recomp-Framework, which has its own MIT license; `install.sh` downloads it together with that license file. FFmpeg comes
from Homebrew on your Mac and is not part of this project.
