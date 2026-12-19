# Installing the port, step by step

`install.sh` builds the port from your own Steam copy of "Call of Duty: Black Ops - OSX" and puts it in place of
Steam's old launcher. Afterwards you start the game with **Play** in Steam, as usual.

## What you need

- A Mac with Apple silicon (M1 or later)
- "Call of Duty: Black Ops - OSX" installed in Steam (version 1.19, the current one on Steam), in any language
- Apple's Command Line Tools, Homebrew, FFmpeg and pkg-config (see step 1)
- An internet connection for the first run: the script downloads Recomp-Framework from GitHub and two Python
  packages

## Step 1: prerequisites (once)

Open **Terminal** (Applications → Utilities). If the Command Line Tools are missing, install them:

```bash
xcode-select --install
```

If Homebrew is missing, follow the instructions on https://brew.sh. Then install FFmpeg (for the game's videos) and
pkg-config:

```bash
brew install ffmpeg pkg-config
```

You don't have to check all this yourself: the script tells you what is missing and which command installs it.

## Step 2: get the port

```bash
git clone https://github.com/uweb3000/blackops-mac-recomp.git
```

```bash
cd blackops-mac-recomp
```

## Step 3: install

1. Quit Black Ops if it is running. Steam itself can stay open.
2. Run the script in the `blackops-mac-recomp` folder:

   ```bash
   ./install.sh
   ```

The script shows its steps as lines starting with `==>`. The first run takes a minute or two, later runs only
seconds. At the end it says:

```
==> Done. Start Call of Duty: Black Ops with Play in Steam.
```

If it says `Error:` instead, the rest of the line tells you what is missing and what to do.

## Step 4: play

Start "Call of Duty: Black Ops - OSX" in Steam with **Play**. Saves and settings are kept in
`~/Library/Application Support/BlackOps-recomp`.

## What the script changes in the Steam folder

One file: Steam's launcher `CoDBlackOps.app/Contents/MacOS/CoDBlackOps`. The original stays next to it as
`CoDBlackOps.original`. Nothing else in the game's folder changes. Aspyr already marked the app as a game, so macOS
Game Mode needs no change.

## When to run the script again

- **After "Verify integrity of game files" in Steam, or after a game update:** Steam then puts its old launcher back
  and Play starts nothing. Run `./install.sh` again.
- **After `brew upgrade` gave FFmpeg a new major version:** the game no longer starts. `./install.sh` notices this and
  builds the video part again.
- **After updating this repository** (`git pull`): run `./install.sh` to build and install the new version.

## Undo

```bash
./install.sh --uninstall
```

This puts Steam's original launcher back. Your saves are kept. In Steam you can do the same: right-click the game →
Properties → Installed Files → "Verify integrity of game files".

## More options

- `./install.sh --build-only` builds the port and changes nothing in the Steam folder.
- `./install.sh --game "<folder>"` names the game's folder if the script doesn't find it. Normally it looks in all of
  Steam's libraries, external drives included.
- `./install.sh --help` lists these options.
