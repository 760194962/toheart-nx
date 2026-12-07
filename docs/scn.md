# ToHeart (PC, 1997) scenario format — bytecode and text

Asset formats (LEAFPACK, LZSS, LF2, KNJ, P16, LFG) are documented in
[video-game-research/leaf/to-heart-dat.md](https://github.com/760194962/video-game-research/blob/main/leaf/to-heart-dat.md).
Addresses below are VAs in the 1997 `LVNS3.EXE` (206,336 bytes).

Status marks: **[verified]** checked against all 993 scripts or the EXE;
**[inferred]** from data only; **[?]** not analysed yet.

## 1. File layout

Each `.SCN` holds 2 compressed blocks: block 0 = bytecode, block 1 = messages.
Each block (after LZSS + inverting every byte) is `u16 n`, `u16 offset[n]`, data.
Entry `i` runs from `offset[i]` to `offset[i+1]` (last one to the block end).

## 2. Bytecode (block 0)

Interpreter: `0x40CAC0`. Opcode byte − `0x20`, switch on `0x00–0x88`
(index table `0x40DC98`, jump table `0x40DB08`); loop continues at `0x40DAD6`.

Argument lengths were taken from each handler's pointer arithmetic and then
checked by linear disassembly of every entry of all 993 scripts:
**3665 of 3668 entries end exactly at their boundary [verified]**. The 3 that
do not are in `00F1`–`00F3` (demo/promo leftovers), which use sub-commands
`0x14`–`0x17` of opcode `21` that this EXE does not have.

| Op | Args | Meaning |
|---|---|---|
| `20` | 0 | stop the interpreter loop [verified] |
| `21` | 1+ | sub-command via `0x401D30`: `00` stop, `01`/`02` 3 bytes (drawing), `03` 0 bytes, `04`–`07` none (default), `08` u32 milliseconds wait [verified] |
| `22` | 1 | call entry n of this script and come back [verified] |
| `24` | 2+2n | choice: `msg n {text, rel_jump}×n` (`0x410330`) [verified length] |
| `28` | 3 | load script `(a<<8)|b`, jump to entry c [verified] |
| `29` | 1 | jump to entry n [verified] |
| `2B` | 2 | choice from a pre-registered list (`0x410490`) [verified length] |
| `2D`, `2F` | 3 | store a return point (script, entry) [inferred] |
| `2E`, `30` | 0 | return to the stored point [verified] |
| `55` | 1 | skip n+1 bytes (relative jump) [verified] |
| `56`–`5B` | 3 | `var[a] ? b` → skip c bytes; `56` is `==` [verified]; others are the other comparisons [?] |
| `6A`, `69` | 1 | show message n [inferred] |
| `61` | 2 | probably `var[a] = b` [inferred] |
| `FF` | 0 | end of script |

All other opcodes: argument count known (see `tools/scndis.py`), meaning [?].

## 3. Messages (block 1)

Interpreter: `0x4122C9`. A byte < `0x20` starts a 2-byte big-endian character
(value − 1 = glyph number). `0xAF` ends a message. Otherwise: control code,
switch on byte − `0x25` (index `0x413820`, jumps `0x4136CC`). Bytes without a
handler are ignored. With the LZSS window correctly initialised to `0xFF`
(see the asset notes), only 189 unhandled bytes remain over all scripts.

| Code | Args | Meaning |
|---|---|---|
| `B0` | 0 | new line: x = left margin, y += 30; ignored right after an automatic wrap [verified] |
| `B1` | 0 | x = 0; y += 30 unless right after an automatic wrap [verified] |
| `B2` | 0 | wait for click (cursor icon `0xFA`) [verified] |
| `B3` | 0 | wait for click (icon `0xFD`), page end [verified wait; clearing [?]] |
| `43` | 3 | calls `0x421560` with (a, b<<8|c) [?] |
| others | see `src/text.c` | lengths from the handlers [verified by boundary check], meanings [?] |

Layout (`0x4134E3`–`0x4135D8`) [verified]:

- Start at (16, 10). Each character advances x by 24; line height 30.
- When x ≥ 592 the line wraps, unless the character is in the 37-entry kinsoku
  table at `0x4279F8` (。、」… may hang) and x < 616.
- After drawing, if x ≥ 616 the line wraps.
- Character value `0x1FFF` is drawn as a blank.

## 4. Message display (from `0x4025C0`) [verified]

- Before a message is drawn, a copy of the palette is made and
  `0x40F230` scales entries `0x00–0xE3` to `level / N` with `level = N × 10 / 15`:
  the background and characters are shown at **2/3 brightness** while text is up.
  Entries `0xE4` and above are left unchanged.
- In-game text is drawn with colour `0xE5` and shadow `0xE4`. The fixed system
  palette set at `0x403430` makes `0xE4` black and `0xE5` white.
- `0x414540` draws the shadow at (+2, +2) first, then the text colour.
