# toheart-nx

A from-scratch reimplementation of the **ToHeart (Leaf, 1997, PC)** engine with SDL2, aiming to
run the original PC data faithfully on **Nintendo Switch** (homebrew `.nro`) and on PC.

No game data is included. You need your own copy of the 1997 PC version.

## Status: v0.1 — format test viewer

Not playable yet. It opens the original archives, shows a background and pages through
the scenario text with the original font and the original line-layout rules.

| Part | State |
|---|---|
| LEAFPACK archives (key derived at runtime) | done |
| LF2 images | done |
| KNJ font, text layout (wrap, kinsoku) | done |
| Message control codes | waits / newlines done, the rest skipped |
| Script bytecode | argument lengths done, semantics in progress |
| Sound effects (P16), CD music, saves, menus, effects | not started |

## Testing v0.1

Every push to `main` is built by GitHub Actions and published to the
[`nightly` pre-release](https://github.com/760194962/toheart-nx/releases/tag/nightly):
`toheart-nx-windows.zip` (exe + SDL2.dll) and `toheart-nx.nro`.

**PC (Windows):** put `toheart-nx.exe` and `SDL2.dll` in the ToHeart folder (next to
`LVNS3DAT.PAK` and `LVNS3SCN.PAK`) and run it, or run `toheart-nx.exe <ToHeart folder>`.

**Switch (Atmosphère + hbmenu):** copy `toheart-nx.nro`, `LVNS3DAT.PAK` and `LVNS3SCN.PAK`
to `sdmc:/switch/toheart/`. Launch hbmenu from a game title (hold R) rather than the album.

| Action | Switch | PC |
|---|---|---|
| next line / page | A, touch | Enter, Space, Z, left click |
| next / previous script file | R / L, D-pad right / left | → / ←, PageDown / PageUp |
| next / previous message | D-pad down / up | ↓ / ↑ |
| next background | X | X |
| info bar on/off | Y | F1 |
| quit | + | Esc |

Things to check against the original: wrong or missing characters, line breaks in
different places, text that should be on a new page.

## Building

PC: `cmake -S . -B build && cmake --build build` (needs SDL2).
Switch: devkitPro with `switch-sdl2`, then `make -f Makefile.switch`.

Test without a window: `toheart-nx <dir> --shot out.bmp 0005.SCN <msg> <advances> [BG.LF2]`.

## Layout

- `src/` — engine (C99 + SDL2)
- `tools/` — Python tools: `leafpack.py` (unpack/repack, byte-identical), `lf2.py` (→ PNG),
  `p16.py` (→ WAV), `scn.py` (blocks/entries), `scndis.py` (bytecode lengths)
- `docs/scn.md` — bytecode and message format notes
