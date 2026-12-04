# Penguin Explosion

Play *Prinny: Can I Really Be the Hero?* and *Prinny 2: Dawn of Operation Panties, Dood!* natively on Windows and Linux. Penguin Explosion recompiles the games' own code into native code **on your PC, from your own Nintendo Switch dump and keys**. This repository contains no game data.

> Penguin Explosion is an independent fan project. It is not affiliated with, endorsed by or sponsored by Nippon Ichi Software, NIS America, Engine Software or Nintendo. *Prinny* is © Nippon Ichi Software; Nintendo Switch is a trademark of Nintendo.

## Status

**0.1.0 is an early pre-release.** What works:

- Finding your dumps (NSP or XCI, any region, base game plus update in any combination, including the two-game bundle cartridge), decrypting them with your keys, applying the update and checking every byte against the dump's own hashes.
- Prinny 1 and Prinny 2, Western 1.0.0, 1.0.2 and 1.0.3, recompiled to native code on your PC and played in a window with sound and a controller. Prinny 1 has been played through its first six stages; Prinny 2 into its second stage. Saving and loading work in both.
- A launcher (pick the game, install, play) and an in-game menu (F1, or L3+R3 on a gamepad): full screen, internal resolution (Original or High), widescreen (21:9 and 32:9), improved fonts, sprite filter, frame rate up to 360 fps with frames drawn in between, controls, docked mode, language, player name, saves import and export.
- Keyboard: arrows, X = A, Z = B, Enter = Plus; F11 toggles full screen.

Not tested yet: **Linux** (it builds and its tests pass on GitHub's machines, but nobody has played on it), the **Japanese** versions (they recompile, but no dump has been tried), Prinny 1 past stage 6 and Prinny 2 past stage 2. The first start is slow while the game compiles its shaders; they're cached for the next time. Plans, progress and known gaps are in [program/docs/DESIGN.md](program/docs/DESIGN.md).

## Playing a release

Download the zip for Windows (the `-portable` one keeps everything in its own folder), or the AppImage or tarball for Linux, from the repository's Releases page, and unpack it anywhere. Start `penguin.exe` (Linux: `penguin`): the launcher shows the games folder it reads (by default `%APPDATA%\Penguin Explosion\games`, `~/.local/share/penguin-explosion/games` on Linux, or `data/games` next to the program in the portable zip). Put your dumps and your `prod.keys` there, then INSTALL and PLAY.

## What you need

- Your own dump of either game, or both: NSP or XCI, Western (North America / Europe) or Japanese, version 1.0.0, or the 1.0.2 or 1.0.3 update (1.0.0 / 1.0.1 in Japan: they recompile, but have never been tested and may not work).
- Your console's `prod.keys` (dumped with Lockpick_RCM from your own Switch). Put it in `games/` next to your dumps.

## Build

**Windows.** Install the tools once, from PowerShell:

```powershell
winget install --id Git.Git -e
winget install --id Microsoft.VisualStudio.2022.BuildTools -e --override "--wait --passive --add Microsoft.VisualStudio.Workload.VCTools --add Microsoft.VisualStudio.Component.VC.CMake.Project --includeRecommended"
```

Get the source with its submodules (SDL3 and TinyCC): `git clone --recursive`, or `git submodule update --init` in an existing checkout (`program/scripts/bootstrap` does it too). Then double-click **`rebuild.bat`**: it finds Visual Studio, builds, runs the tests and opens the launcher. By hand, in **Developer PowerShell for VS 2022**:

```powershell
cd program
cmake --preset windows-msvc
cmake --build --preset windows-msvc
```

**Linux.** You need `git cmake ninja-build gcc`.

```sh
cd program
cmake --preset linux-release
cmake --build --preset linux-release
```

The build puts `penguin` in `builds/` (on Windows `penguin.exe`, the launcher, and `penguin-cli.exe`, the same program for the command line). Run the tests with `ctest --preset <preset>` from `program/`; they need no game data.

**GCC on Windows** (a check of the code under GCC's warnings, as Linux builds it, without Linux): with MSYS2's MinGW-w64 GCC (`C:\msys64\mingw64\bin`) on the `PATH`, `cmake --preset windows-gcc` then `cmake --build --preset windows-gcc` (warnings are errors). The Linux-only code: with MSYS2's own POSIX GCC (`pacman -S gcc`), `bash program/scripts/posix_check.sh` from an MSYS2 shell compiles every file as POSIX code and runs the core tests.

**Release package.** After a build, from `program/`: `cpack --config build/windows-msvc/CPackConfig.cmake -C RelWithDebInfo` (Linux: `cpack --config build/linux-release/CPackConfig.cmake`). It writes `build/<preset>/package/penguin-explosion-<version>-<os>-x64.zip` (`.tar.gz` on Linux): the programs, `penguin-tcc` with its `tcc/` folder, the README and the licences. Unpacked anywhere, it keeps its data in `%APPDATA%\Penguin Explosion` (`~/.local/share/penguin-explosion`), or in `data/` next to it when a `portable.txt` file is there.

## Command line

```sh
penguin --cli scan                       # list your dumps and the games in them
penguin --cli identify <file>            # everything inside one NSP or XCI
penguin --cli keys                       # check your keys file
penguin --cli verify <game id>           # check a game against the dump's hashes
penguin --cli extract <game id>          # write its files (update applied) to recompiled/
penguin --cli install <game id>          # copy it out of the dump, so it runs without the dump and keys
penguin --cli recompile <game id>        # turn its code into native code (about 30 s; INSTALL in the launcher does it)
penguin --cli boot <game id>             # start it (native code where recompiled) and report where it stops
penguin --cli run <game id>              # the same, in a window (OpenGL 4.5), with sound and a controller
penguin --cli vfs <game id> list         # the game's own archives (list, check, extract)
penguin --cli help
```

Game ids look like `prinny1-west-1.0.3` (`scan` lists them). Without `--cli`, `penguin` opens the launcher: pick a game with Left/Right, INSTALL it once, then PLAY.
