# CLAUDE.md: working on Penguin Explosion

The shared rules and method come from `../CLAUDE.md` (the PCUP playbook): read it first. This file adds what is particular to Penguin Explosion.

Read `program/docs/DESIGN.md` next: it is the single reference (decisions, how each part works, supported versions, what the dumps showed, known gaps and next steps).

Layout: `Penguin-Explosion/` is the repository. `program/` is the project itself (CMake, src, tests, scripts, docs), `libs/` the external submodules (SDL3, TinyCC), `games/` the user's dumps and keys, `builds/` the built executables, `recompiled/` the extracted and recompiled games and user data. `games/` (except its README), `builds/` and `recompiled/` are git-ignored: executables ship as release artifacts.

## Rules from the user

- **Always commit and push** every change to `main` when it's ready (PCUP rule, the user, 2026-12-09); tags and releases only when the user asks. The remote is github.com/r44x/penguin-explosion (`origin`, branch `main`, public; first pushed 2026-12-04, 0.1.0 released the same day).
- **No game data in the repo**, ever: no dumps, keys, extracted files or generated C. Addresses, IDs and hashes are fine.
- **Dependencies:** SDL3 and TinyCC (submodules) only. Don't add libraries. No FFmpeg: video decoding, if needed, is written here.
- TinyCC stays a **separate executable** (`penguin-tcc`): never link libtcc into `penguin` (MIT vs LGPL).
- Keys come only from `games/`, the data folder, the `keys_path` setting or `--keys`. Never look in emulator folders. Never print, log or copy key values.
- Windows (MSVC) and Linux must both build. Keep C11 and warning-free under `-Wall -Wextra -Wpedantic` and MSVC `/W4` (check with `-DPEN_WERROR=ON`). No WSL (the user's decision): check GCC with `cmake --preset windows-gcc` (MSYS2's MinGW GCC, `C:\msys64\mingw64\bin` on the PATH; warnings are errors, nothing copied to `builds/`), and the Linux-only code with `C:\msys64\usr\bin\bash.exe -lc "bash /c/Users/raven/Desktop/PCUP/Penguin-Explosion/program/scripts/posix_check.sh"` (MSYS2's POSIX GCC, installed).
- **Version table:** whenever work touches a specific version of a game, show the user the table of all versions (ID, Code, Confidence: `program/docs/DESIGN.md`, "Supported versions", in PCUP's format), updated with what the work changed, and copy it to `PCUP/PROJECTS.md`.
- **Both games, always:** every improvement made for one Prinny game (Sharp Text fonts, button labels, overlay and menu options, saving, widescreen, fixes) must work in the other one too, on every version of each. Find the other game's equivalent (its font sheet, its prompt sheet, its save flow, its addresses) and add it in the same change, then check it in that game; when it can't be done yet, say so to the user and add it to DESIGN.md's "Known gaps" and the PROJECTS.md backlog.
- The user tests with `rebuild.bat`. Don't run `builds\penguin.exe` or `builds\penguin-cli.exe` yourself (a running copy locks it and breaks the next rebuild): use the copies in `program\build\windows-msvc\RelWithDebInfo\` with `--data <scratch folder> --games <Penguin-Explosion\games>` (`penguin-cli.exe` for the command line; `penguin.exe` is the launcher, a GUI program, whose games folder comes from `games_dir` in `<data>\penguin.ini`).

## Conventions

- Code style: 4-space indent, braces on the same line, `snake_case`. Short comments say *why* (format facts, game quirks).
- Log through `core/log.h` (`LOGI/LOGW/LOGE/LOGD/LOGT` with a subsystem). No printf in library code; the CLI prints.
- Every dump level is a `storage` (`nx/storage.h`); new formats read through storages, not files.
- Format and game facts discovered from the dumps go into `program/docs/DESIGN.md`, with the offset or command that showed them.
- New tests go in `program/tests/` and into the `foreach(t ...)` list in `program/CMakeLists.txt`. Tests never use game data (hand-built images and published test vectors only).
- Things for the user to check are asked in the chat.

## Checking a change on the real dumps

```
penguin --cli keys
penguin --cli scan
penguin --cli verify prinny1-west-1.0.3      # every block against the dump's hashes, update applied
penguin --cli extract prinny1-west-1.0.3 --out <folder>
penguin --cli nso prinny1-west-1.0.3          # loads and hash-checks every module
penguin --cli boot prinny1-west-1.0.3 --trace-ipc   # runs it; says where and why it stopped
penguin --cli run prinny1-west-1.0.3 --steps 2000000000   # in a window; see DESIGN.md for the PEN_SCREENSHOT / PEN_DEBUG_* switches
penguin --cli vfs prinny1-west-1.0.3 check      # decompresses every entry of the game's VFS3 archives
```

Booting: when the game stops at a service or command "that isn't written yet", write it in `src/hos/services/` (register new services in `src/hos/services.c`). Write commands from public documentation of the Switch's interfaces, never from other emulators' code. New interpreter instructions get a case in `tests/test_cpu.c` (hand-assembled encodings).
