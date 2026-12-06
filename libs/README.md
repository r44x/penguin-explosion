# Third-party code

- `SDL/`: SDL3 (zlib licence), a git submodule pinned to release-3.4.22, built statically.
- `fonts/`: Inter Tight, Space Grotesk and JetBrains Mono (SIL Open Font License 1.1, `fonts/OFL-*.txt`), the launcher's and the in-game overlay's text, baked into `ui_fonts.h`.
- `kenney/`: Kenney Input Prompts (CC0), the button pictures (`prompts.h`).
- `tinycc/`: TinyCC (LGPL 2.1), a git submodule at the commit SBPC uses (e9e9e7f). Built as its own program, `penguin-tcc`, which compiles the recompiler's generated C; never linked into `penguin`.
