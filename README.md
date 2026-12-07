# toheart-nx

A from-scratch reimplementation of the **ToHeart (Leaf, 1997, PC)** engine with SDL2, aiming to
run the original PC data faithfully on **Nintendo Switch** (homebrew `.nro`) and on PC.

No game data is included. You need your own copy of the 1997 PC version — ideally as a
CD image (`.cue` + `.bin`), which the engine reads directly: no unpacking, no music rips.

## Status: v0.2 — plays the scenario

Starts the game from the beginning and follows the original script: backgrounds,
event CGs, character sprites (with the time-of-day palettes from `CHR_PAL.DAT`),
messages with the original layout, typing speed and wait icons, both kinds of choices.

| Part | State |
|---|---|
| Archives, images, font, text layout, typing, wait icons | done |
| Script interpreter: variables, conditions, jumps, calls, day changes | done |
| Backgrounds, CGs, character sprites | done (positions/palettes from the EXE) |
| Choices (normal and place selection) | done (look approximate) |
| Screen transitions | done (a few approximated) |
| Calendar / clock animations | not yet (only the date/time variables change) |
| Reading the CD image (.cue/.bin): data track + CD-DA | done |
| CD music, sound effects | done |
| Right-click menu, save/load, title screen, album | not yet |

## Testing

Every push to `main` is built by GitHub Actions and published to the
[`nightly` pre-release](https://github.com/760194962/toheart-nx/releases/tag/nightly):
`toheart-nx-windows.zip` (exe + SDL2.dll) and `toheart-nx.nro`.

**Game data.** The engine looks in its folder (or the folder / `.cue` given on the
command line) for, in this order:

1. a CD image of the 1997 disc: a `.cue` with its `.bin` (one BIN for the whole disc,
   or one file per track as redump dumps are). `LVNS3DAT.PAK` and `LVNS3SCN.PAK` are
   read from the data track and the music is played from the CD audio tracks, exactly
   as on the disc. The file name inside the cue may differ in case from the real one.
2. otherwise `LVNS3DAT.PAK` + `LVNS3SCN.PAK` from an installed copy, with the music as
   `music/Track02.mp3` … `Track35.mp3` (the files an `_inmm` setup uses).

**PC (Windows):** put `toheart-nx.exe` and `SDL2.dll` next to the image (or the PAKs) and
run it, or run `toheart-nx.exe <folder or .cue>`.

**Switch (Atmosphère + hbmenu):** copy `toheart-nx.nro` and the `.cue` + `.bin` to
`sdmc:/switch/toheart/`. Launch hbmenu from a game title (hold R) rather than the album.

| Action | Switch | PC |
|---|---|---|
| next line / page, confirm | A, touch | Enter, Space, Z, left click |
| move in a choice | D-pad up / down | ↑ / ↓ |
| info bar on/off | Y | F1 |
| quit | + | Esc |

Things to check against the original: wrong or missing characters, line breaks in
different places, text that should be on a new page.

## Building

PC: `cmake -S . -B build && cmake --build build` (needs SDL2).
Switch: devkitPro with `switch-sdl2`, then `make -f Makefile.switch`.

Test without a window: `toheart-nx <dir> --shot out.bmp <presses>` (choices take the first option).

## Layout

- `src/` — engine (C99 + SDL2)
- `tools/` — Python tools: `leafpack.py` (unpack/repack, byte-identical), `lf2.py` (→ PNG),
  `p16.py` (→ WAV), `scn.py` (blocks/entries), `scndis.py` (bytecode lengths)
- `docs/scn.md` — bytecode and message format notes

`src/third_party/dr_mp3.h` is dr_mp3 by David Reid (public domain / MIT-0).
