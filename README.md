# Penguin Explosion: Prinny 1 and 2 on PC

<a href="https://recomplauncher.com/game/penguin-explosion"><picture><source media="(prefers-color-scheme: dark)" srcset="https://recomplauncher.com/assets/press/launcher/badge-light.svg"><img alt="Get it on RecompLauncher" src="https://recomplauncher.com/assets/press/launcher/badge-dark.svg" height="48"></picture></a>

Play *Prinny: Can I Really Be the Hero?* and *Prinny 2: Dawn of Operation Panties, Dood!* natively on Windows and Linux. Penguin Explosion turns the games from **your own Nintendo Switch copy** into a native PC program: no emulator. It comes with no game data.

> Penguin Explosion is an independent fan project. It is not affiliated with, endorsed by or sponsored by Nippon Ichi Software, NIS America, Engine Software or Nintendo. *Prinny* is © Nippon Ichi Software; Nintendo Switch is a trademark of Nintendo.

## Features

- Both games, with sound, music and saves
- Keyboard and gamepads (Xbox, PlayStation, Switch Pro, Steam and others), with rebinding
- Widescreen: 21:9 and 32:9, showing more of each stage while the HUD and menus keep their shape
- A higher internal resolution, sharper fonts and an optional sharp sprite filter
- Smoother motion: up to 360 frames a second, with frames drawn in between (the game keeps its own pace)
- Button pictures to match your controller: Switch, Xbox or PlayStation
- An in-game menu (F1) for all of it, plus controls for keyboard and gamepad, docked or handheld mode, language, your player name and save import and export as a .zip

Penguin Explosion is still in progress: expect rough edges.

## Supported versions

| Game | Version | Status |
|---|---|---|
| Prinny: Can I Really Be the Hero? | Western 1.0.0, 1.0.2, 1.0.3 | Playable: tested through the first six stages |
| Prinny 2: Dawn of Operation Panties, Dood! | Western 1.0.0, 1.0.2, 1.0.3 | Playable: tested into the second stage |
| Either game | Japanese 1.0.0, 1.0.1 | Untested: they should work, but no one has tried them yet |

Your copy can be an **NSP** or **XCI**, the base game with or without its update, including the cartridge with both games. The 1.0.1 update isn't supported: use 1.0.3 (or 1.0.0 without an update). Penguin Explosion recognises the games by what's inside the files, not by their names.

## What you need

- Your own dump of either game, or both.
- Your console's `prod.keys`, dumped from your own Switch. It opens your dump and is never copied. A `title.keys` is only needed for an eShop NSP dumped without its ticket.
- Windows 10 or 11 (64-bit), or Linux with glibc 2.35 or newer (Ubuntu 22.04 and later). A graphics card with OpenGL 4.5.

## Download

Releases are on the [Releases page](https://github.com/r44x/penguin-explosion/releases): a zip for Windows (nothing to install; the portable zip keeps everything next to `penguin.exe`) and an AppImage for Linux (make it executable and run it). [RecompLauncher](https://recomplauncher.com/game/penguin-explosion) installs, sets up and updates Penguin Explosion for you: pick your dumps and keys, then press Play.

Linux builds are made and tested automatically, but no one has played on Linux yet.

## Play

1. Start Penguin Explosion. Put your dumps and your `prod.keys` in its games folder (subfolders are fine); if it finds none, **Open games folder** opens it for you.
2. The launcher shows a cartridge for each game it finds. Select one with Left / Right and press **Recompile**. The first time, Penguin Explosion copies the game out of your dump and prepares it (about a minute). After that, your dump isn't needed any more.
3. Press **Play**. The very first start is slower while the game's shaders are prepared; they're kept for next time.
4. Press **F1** (or **L3+R3** on a gamepad) at any time for the in-game menu.

| Switch | Keyboard | Gamepad |
|---|---|---|
| D-pad | Arrow keys | D-pad or left stick |
| A / B | X / Z | Right / bottom face button |
| X / Y | S / A | Top / left face button |
| L / R | Q / W | LB / RB (L1 / R1) |
| ZL / ZR | 1 / 2 | LT / RT (L2 / R2) |
| + / − | Enter / Backspace | Start / Back |

By default the gamepad's face buttons act by position, as on a Switch controller, whatever is printed on them. **F11** switches full screen. Rebind keys and gamepad buttons under **F1 → Controls**.

Your settings, saves and prepared games are kept in `%APPDATA%\Penguin Explosion` on Windows and `~/.local/share/penguin-explosion` on Linux (next to the program with the portable zip).

## For developers

Building, the command line and the code layout are in [program/docs/DEVELOPMENT.md](program/docs/DEVELOPMENT.md). How Penguin Explosion works, what the dumps showed, known gaps and next steps are in [program/docs/DESIGN.md](program/docs/DESIGN.md).

## Licence

Penguin Explosion is MIT-licensed. It uses [SDL3](https://libsdl.org) (zlib) and [TinyCC](https://github.com/TinyCC/tinycc) (LGPL), the fonts Inter Tight, Space Grotesk and JetBrains Mono (SIL Open Font License 1.1), and Kenney's Input Prompts (CC0). Details are in [DEVELOPMENT.md](program/docs/DEVELOPMENT.md#licences).

Penguin Explosion is an independent fan project. It is not affiliated with, endorsed by or sponsored by Nippon Ichi Software, NIS America, Engine Software or Nintendo. *Prinny* is © Nippon Ichi Software; Nintendo Switch is a trademark of Nintendo.
