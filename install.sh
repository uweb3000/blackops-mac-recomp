#!/bin/bash
# Call of Duty: Black Ops (Mac, Aspyr, Steam) on Apple Silicon: build the port from your own copy of the game and
# install it so Steam's Play button starts it.
#
#   ./install.sh               build (first run: a few minutes) and install
#   ./install.sh --build-only  build only, change nothing in the Steam folder
#   ./install.sh --uninstall   put Steam's original files back
#   ./install.sh --game "<folder>"   the game's Steam folder, if it isn't found on its own
#
# Needs: an Apple Silicon Mac, Apple's Command Line Tools, Homebrew with ffmpeg and pkg-config, git, python3.
# In the game's Steam folder it changes one file, Steam's launcher CoDBlackOps.app/Contents/MacOS/CoDBlackOps: the port
# takes its place and the original stays next to it as CoDBlackOps.original. (Aspyr's Info.plist already marks the game
# as a game, so macOS turns on Game Mode for it.) Steam's "Verify integrity of game files" also restores the launcher. Saves and settings stay in
# ~/Library/Application Support/BlackOps-recomp. Run it again after a game update or after `brew upgrade` moved
# ffmpeg to a new major version (the game then doesn't start until the port is rebuilt).
set -euo pipefail
cd "$(dirname "$0")"
HERE="$(pwd)"

FW_URL="https://github.com/NightSightProductions/Recomp-Framework.git"
FW_COMMIT="7e2b6e3"
GAME_DIR_NAME="Call of Duty Black Ops - OSX"
GAME_SHA256="805c70f74b5e5e6d21990094728b623185ef9fca59fd8db7a142562086e4b43f"   # AppCoDSP 1.19 (130363 steam)

say()  { printf '\033[1m==>\033[0m %s\n' "$*"; }
fail() { printf '\033[31mError:\033[0m %s\n' "$*" >&2; exit 1; }

MODE=install GAME=""
while [ $# -gt 0 ]; do
    case "$1" in
        --build-only) MODE=build ;;
        --uninstall)  MODE=uninstall ;;
        --game)       shift; GAME="${1:-}" ;;
        -h|--help)    sed -n '2,15p' "$0" | sed 's/^# \{0,1\}//'; exit 0 ;;
        *)            fail "unknown option $1 (see --help)" ;;
    esac
    shift
done

# ---- the game's Steam folder: --game, else every Steam library in libraryfolders.vdf ----
find_game() {
    local vdf="$HOME/Library/Application Support/Steam/steamapps/libraryfolders.vdf" lib
    local libs=("$HOME/Library/Application Support/Steam")
    if [ -f "$vdf" ]; then
        while IFS= read -r lib; do libs+=("$lib"); done < <(sed -n 's/^[[:space:]]*"path"[[:space:]]*"\(.*\)"[[:space:]]*$/\1/p' "$vdf")
    fi
    for lib in "${libs[@]}"; do
        if [ -d "$lib/steamapps/common/$GAME_DIR_NAME/CoDBlackOps.app" ]; then echo "$lib/steamapps/common/$GAME_DIR_NAME"; return; fi
    done
}
[ -n "$GAME" ] || GAME="$(find_game)"
[ -n "$GAME" ] || fail "\"$GAME_DIR_NAME\" not found in your Steam libraries. Install it in Steam, or pass --game \"<its folder>\"."
APP="$GAME/CoDBlackOps.app"
MACOS="$APP/Contents/MacOS"
LAUNCHER="$MACOS/CoDBlackOps"
PLIST="$APP/Contents/Info.plist"
SP="$APP/Contents/AppCoDSP.app/Contents/MacOS/AppCoDSP"
[ -f "$SP" ] && [ -f "$PLIST" ] || fail "$APP is incomplete. Let Steam verify the game's files."
say "Game: $GAME"

is_original_launcher() { file "$1" | grep -q 'i386'; }
game_running() { pgrep -f "$MACOS/CoDBlackOps" >/dev/null; }

# ---- uninstall ----
if [ "$MODE" = uninstall ]; then
    game_running && fail "Black Ops is running. Quit it first."
    if [ -f "$MACOS/CoDBlackOps.original" ]; then
        is_original_launcher "$MACOS/CoDBlackOps.original" || fail "$MACOS/CoDBlackOps.original isn't Steam's launcher; not touching it."
        mv -f "$MACOS/CoDBlackOps.original" "$LAUNCHER"
        say "Steam's launcher is back."
    else
        say "No saved launcher: nothing to put back."
    fi
    say "Done. Your saves stay in ~/Library/Application Support/BlackOps-recomp."
    exit 0
fi

# ---- what the build needs ----
[ "$(uname -m)" = arm64 ] || fail "this port is for Apple Silicon Macs."
xcode-select -p >/dev/null 2>&1 && command -v clang >/dev/null || fail "Apple's Command Line Tools are missing. Run: xcode-select --install"
command -v git >/dev/null || fail "git is missing. Run: xcode-select --install"
command -v python3 >/dev/null || fail "python3 is missing. Run: xcode-select --install"
BREW="$(command -v brew || true)"
[ -n "$BREW" ] || [ ! -x /opt/homebrew/bin/brew ] || BREW=/opt/homebrew/bin/brew
[ -n "$BREW" ] || fail "Homebrew is missing. See https://brew.sh"
export PATH="$("$BREW" --prefix)/bin:$PATH"
command -v pkg-config >/dev/null && pkg-config --exists libavcodec libavformat libavutil \
    || fail "ffmpeg (for the game's videos) or pkg-config is missing. Run: brew install ffmpeg pkg-config"

[ "$(shasum -a 256 "$SP" | cut -c1-64)" = "$GAME_SHA256" ] \
    || fail "$SP is not the version this port was made for (Steam 1.19, build 130363). Let Steam verify the game's files."

# ---- Python tools, the framework and the patch ----
if [ ! -x .venv/bin/python ]; then
    say "Setting up the Python tools (.venv)"
    python3 -m venv .venv
fi
.venv/bin/python -m pip install -q --disable-pip-version-check -r requirements.txt

if [ ! -d Recomp-Framework/.git ]; then
    say "Getting Recomp-Framework ($FW_COMMIT)"
    git clone -q "$FW_URL" Recomp-Framework
    git -C Recomp-Framework -c advice.detachedHead=false checkout -q "$FW_COMMIT"
    git -C Recomp-Framework apply "$HERE/patches/recomp-framework.patch"
elif ! git -C Recomp-Framework apply --reverse --check "$HERE/patches/recomp-framework.patch" 2>/dev/null; then
    [ "$(git -C Recomp-Framework rev-parse --short=7 HEAD)" = "$FW_COMMIT" ] || fail "Recomp-Framework/ is not at $FW_COMMIT. Delete the folder and run again."
    if git -C Recomp-Framework apply --check "$HERE/patches/recomp-framework.patch" 2>/dev/null; then
        git -C Recomp-Framework apply "$HERE/patches/recomp-framework.patch"
    else
        fail "Recomp-Framework/ has changes that aren't this port's patch. Delete the folder and run again."
    fi
fi

# ---- build ----
ln -sfn "$SP" orig.bin
# a port linked against an ffmpeg that brew has since replaced doesn't start: build its video part and link again
if [ -x build/BlackOpsSP ]; then
    for lib in $(otool -L build/BlackOpsSP | awk '/libav(codec|format|util)/ {print $1}'); do
        [ -f "$lib" ] || { say "ffmpeg changed since the last build: building the video part again"; rm -f build/BlackOpsSP build/m32/bink.o; break; }
    done
fi
if [ ! -f gen/tables.c ] || [ patches/recomp-framework.patch -nt gen/tables.c ] || [ game/hle.txt -nt gen/tables.c ] \
   || [ game/starts.txt -nt gen/tables.c ]; then
    say "Translating the game to C (about a minute)"
    make gen
fi
say "Building the port (a few minutes the first time)"
make -j"$(sysctl -n hw.ncpu)" app
[ -x build/BlackOpsSP ] || fail "the build made no build/BlackOpsSP."
say "Built: $HERE/build/BlackOpsSP"
[ "$MODE" = build ] && exit 0

# ---- install ----
game_running && fail "Black Ops is running. Quit it first."
if is_original_launcher "$LAUNCHER"; then
    if [ -f "$MACOS/CoDBlackOps.original" ] && ! cmp -s "$LAUNCHER" "$MACOS/CoDBlackOps.original"; then
        mv -f "$MACOS/CoDBlackOps.original" "$MACOS/CoDBlackOps.original.old"   # Steam updated its launcher: keep the new one
    fi
    cp -p "$LAUNCHER" "$MACOS/CoDBlackOps.original"
elif [ ! -f "$MACOS/CoDBlackOps.original" ]; then
    fail "$LAUNCHER is neither Steam's launcher nor the port and there is no saved launcher. Let Steam verify the game's files, then run again."
fi
cp build/BlackOpsSP "$LAUNCHER.new" && mv -f "$LAUNCHER.new" "$LAUNCHER"
say "The port is installed in place of Steam's launcher (saved as CoDBlackOps.original)."

say "Done. Start Call of Duty: Black Ops with Play in Steam."
