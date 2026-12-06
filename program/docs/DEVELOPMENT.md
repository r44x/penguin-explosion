# Developing Penguin Explosion

How to build Penguin Explosion, run it from the command line and find your way around the code. How each part works, what the dumps showed and what's next are in [DESIGN.md](DESIGN.md).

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

**Linux.** You need `git cmake ninja-build gcc` and SDL3's usual development packages (the list is in [.github/workflows/ci.yml](../../.github/workflows/ci.yml)).

```sh
./program/scripts/bootstrap.sh        # first time only
cd program
cmake --preset linux-release
cmake --build --preset linux-release
```

The build puts `penguin` in `builds/` (on Windows `penguin.exe`, the launcher, and `penguin-cli.exe`, the same program for the command line), with its compiler, `penguin-tcc`, and its `tcc/` folder. Run the tests with `ctest --preset <preset>` from `program/`; they need no game data. Before a change that can affect the game is done, run the deep test (`python program/scripts/deep_test.py`, see DESIGN.md, "Deep test").

**Warnings.** The code is C11 and warning-free under `-Wall -Wextra -Wpedantic` and MSVC `/W4`: check with a clean build in a separate folder and `-DPEN_WERROR=ON`.

**GCC on Windows** (a check of the code under GCC's warnings, as Linux builds it, without Linux): with MSYS2's MinGW-w64 GCC (`C:\msys64\mingw64\bin`) on the `PATH`, `cmake --preset windows-gcc` then `cmake --build --preset windows-gcc` (warnings are errors). The Linux-only code: with MSYS2's own POSIX GCC (`pacman -S gcc`), `bash program/scripts/posix_check.sh` from an MSYS2 shell compiles every file as POSIX code and runs the core tests.

## Command line

```sh
penguin --cli scan                       # list your dumps and the games in them
penguin --cli identify <file>            # everything inside one NSP or XCI
penguin --cli keys                       # check your keys file
penguin --cli verify <game id>           # check a game against the dump's hashes
penguin --cli extract <game id>          # write its files (update applied) to recompiled/
penguin --cli install <game id>          # copy it out of the dump, so it runs without the dump and keys
penguin --cli recompile <game id>        # turn its code into native code (INSTALL in the launcher does it)
penguin --cli boot <game id>             # start it (native code where recompiled) and report where it stops
penguin --cli run <game id>              # the same, in a window (OpenGL 4.5), with sound and a controller
penguin --cli vfs <game id> list         # the game's own archives (list, check, extract)
penguin --cli prepare --prinny1=<dump> --keys=<prod.keys>   # RecompLauncher's setup step, with progress lines
penguin --cli help                       # everything else
```

On Windows, use `penguin-cli.exe` for these, so the terminal shows the output. Game ids look like `prinny1-west-1.0.3` (`scan` lists them). `--play=prinny1` or `--play=prinny2` starts a game set up by `prepare` without the launcher. Debugging switches (environment variables) are described in DESIGN.md.

## The in-game overlay

The F1 / L3+R3 overlay is the PCUP Overlay, defined by `program/overlay.json`: its tabs, rows, ini keys and defaults. The build checks it and embeds it (`penguin-ovtool embed`), and writes `packaging/recomplauncher.json`'s `settings` from it (`penguin-ovtool manifest`), so a setting added to the overlay reaches RecompLauncher by itself; the `overlay_manifest` test fails if the committed manifest is out of step. Rows that need the game (the language and frame rate lists, the recompilation state, Restart, Back to Launcher, the 0.1 save import) are answered by the hooks in `launcher_cli.c` (`play_list`, `play_text`, `play_action` ...). How it looks and works: `PCUP/template/program/docs/OVERLAY.md`; Penguin's choices: DESIGN.md, "In-game overlay".

## Where data lives

Installed and recompiled games, settings, saves and logs live in `recompiled/` when Penguin Explosion runs from this repository's layout, and it reads dumps from `games/`. A copy outside it uses `%APPDATA%\Penguin Explosion` on Windows or `~/.local/share/penguin-explosion` on Linux instead, with a `games` folder inside; `--portable` (or a `portable.txt` file next to the program) keeps them in `data/` next to the program, and `--data <folder>` (or RecompLauncher's `RECOMPLAUNCHER_DATA`) puts them in that folder.

## Releases

`.github/workflows/release.yml` builds every release on GitHub's machines when it's published (or by hand from Actions, without a tag for a test build): the Windows zip and portable zip (from CPack), the Linux AppImage and tarball, and `SHA256SUMS.txt`. Every package carries `recomplauncher.json`, RecompLauncher's setup and settings for Penguin Explosion (`program/packaging/`). `python program/scripts/check_recomplauncher.py` checks it against RecompLauncher's schema; CI runs the same check.

A package can also be made by hand after a build, from `program/`: `cpack --config build/windows-msvc/CPackConfig.cmake -C RelWithDebInfo` (Linux: `cpack --config build/linux-release/CPackConfig.cmake`).

## How it works

Penguin Explosion reads your dump with your keys, finds the games' ARM code, turns it into C, and compiles that C on your PC with the bundled TinyCC. The rest of the Switch the games use (the operating system's services, NVN graphics drawn with OpenGL, audio) is written in C here. Any code it doesn't recompile runs on a built-in interpreter instead. Details are in [DESIGN.md](DESIGN.md).

## Folders

```
games/          your dumps and prod.keys (not committed)
builds/         penguin, penguin-cli, penguin-tcc (built here, shipped as releases, not committed)
recompiled/     installed and recompiled games, settings, saves, logs, the deep test (not committed)
libs/           external code: SDL3 and TinyCC (git submodules), the fonts (Lato; the overlay's
                Inter Tight, Space Grotesk, JetBrains Mono) and Kenney's input prompts
program/        Penguin Explosion itself: CMakeLists.txt, src/, tests/, scripts/, docs/, packaging/
rebuild.bat     Windows: build, test and start
```

Inside `program/src/`:

```
core            files, paths, logging, settings, JSON, zip, processes, threads
crypto          AES, SHA-256, keys
nx              Switch containers: XCI, NSP, NCA, RomFS, NSO (every level a storage)
formats         Zstandard, inflate, JPEG
games           known titles and builds, the game library, installs, the games' VFS3 archives
cpu             the A32 interpreter and its shared instruction semantics
recomp          analysis, C generation, building and loading native code
hos             the games' side of the Switch's operating system: kernel, IPC, services
gpu             NVN, Maxwell shaders to GLSL, the OpenGL renderer
platform        window, sound, input, the overlay's SDL side (SDL3)
ui              the in-game overlay (F1): its definition, state and drawing (no SDL)
tools           penguin-ovtool: checks and embeds overlay.json, writes the manifest's settings
launcher        launcher, settings, the save-slot page, command line
```

## Licences

Penguin Explosion is MIT-licensed. It uses [SDL3](https://libsdl.org) (zlib) and [TinyCC](https://github.com/TinyCC/tinycc) (LGPL 2.1). TinyCC is built unchanged as a separate program, `penguin-tcc`, and must never be linked into Penguin Explosion. The launcher font is [Lato](https://www.latofonts.com/) Bold (SIL Open Font License 1.1, see `libs/lato/`); the in-game overlay's are Inter Tight, Space Grotesk and JetBrains Mono (SIL OFL 1.1, `libs/fonts/`), and its button pictures are [Kenney's Input Prompts](https://kenney.nl/assets/input-prompts) (CC0, `libs/kenney/`). Each package carries these licences and `THIRD-PARTY.txt`, with the SDL3 tag and TinyCC commit it was built from.
