# Third-party code

- `SDL/`: SDL3 (zlib licence), a git submodule pinned to release-3.4.22, built statically.
- `lato/`: Lato Bold by Lukasz Dziedzic (SIL Open Font License 1.1, `lato/OFL.txt`), the launcher's font. `lato_bold.h` is generated from `Lato-Bold.ttf` by `program/scripts/font_to_c.py`.
- `tinycc/`: TinyCC (LGPL 2.1), a git submodule at the commit SBPC uses (e9e9e7f). Built as its own program, `penguin-tcc`, which compiles the recompiler's generated C; never linked into `penguin`.
