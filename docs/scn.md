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

Variables: 256 bytes at `0x434D60`. Relative jumps are counted from the end of
the instruction (signed byte). The interpreter position is the u16 at `0x434D3E`.
The main loop (`0x406726`) calls the interpreter (`0x40CA90`) again and again
until the flag `0x43C64A` is set.

| Op | Args | Meaning |
|---|---|---|
| `20` | 0 | leave this interpreter level and set `0x43C64A` [verified] |
| `21` | 1+ | sub-command via `0x401D30`: `00` stop (sets `0x43C64A`), `01`/`02` 3 bytes (drawing), `03` 0 bytes, `04`–`07` none (default), `08` u32 milliseconds wait [verified] |
| `22` | 1 | run entry n of this script recursively, then continue [verified] |
| `24` | 2+2n | choice: `msg n {text, rel_jump}×n` (`0x410330`) [verified length] |
| `28` | 3 | load script `(a<<8)|b`, go to entry c [verified] |
| `29` | 1 | go to entry n [verified] |
| `2B` | 2 | place choice (ToHeart's "where to go"): candidates are registered beforehand with `SET` into vars `0xB1`–`0xC1`; followed by one `6B` + `GOTO` group per candidate (`0x410490`) [verified length, behaviour inferred] |
| `2D`, `2F` | 3 | store a return point (script, entry) in slot 1 / slot 2 [verified] |
| `2E`, `30` | 0 | go to the point stored in slot 1 / slot 2 [verified] |
| `32`, `33` | 1 | call `0x404650` / `0x4042F0` [?] |
| `3C` | 1 | background (`0x405930`, file name `S%02d%c.LF2`) [verified call; number/letter mapping in progress] |
| `41` / `42` | 1 | event CG `H%02x.LF2` / `V%02x.LF2` (`0x40FF70` / `0x410090`) [verified call] |
| `43` | 3 | character sprite `C%04x.LF2` (`0x421560`, also used by text code `43`) [verified call] |
| `55` | 1 | relative jump [verified] |
| `56`–`5B` | 3 | `var[a]` `==` `!=` `>` `<` `>=` `<=` `b` → jump c [verified] |
| `5C` / `5D` | 1 | jump if `0x410240(0x427708)` is non-zero / zero [verified] |
| `5E` / `5F` | 3 | jump if bit b of `var[a]` is set / clear [verified] |
| `60` | 1 | jump if input flag `0x20` is set [verified] |
| `61` | 2 | `var[a] = b` [verified] |
| `62` | 2 | `var[a] += b` [verified] |
| `63` | 3 | set (c ≠ 0) or clear bit b of `var[a]` [verified] |
| `69`, `6A` | 1 | show message n (`0x4025C0`) [verified] |
| `70`–`7C` | 0–1 | screen/palette transitions (`0x40FB30`, `0x40FB80`, `0x40F6C0`, …) [?] |
| `80`, `88` | 1 | play CD track (`0x401230`) [verified call] |
| `81`, `82`, `85`, `86` | 0 | CD music control (stop / status / fade) [?] |
| `A0` | 1 | load sound effect `TH_VD%02d.P16` (`0x401A20`) [verified call] |
| `A2` | 2 | play sound effect (`0x4016B0`) [verified call] |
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
| `43` | 3 | character sprite: `0x421560(a, b<<8|c)`, the same loader as bytecode `43` [verified call] |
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

## 5. Typing and wait icons [verified]

- After each character the screen is updated and the engine waits
  `byte[0x434878] × 10 ms`. That byte is only ever set to 1, so 10 ms per character.
- A click while typing shows the rest up to the next wait at once (`0x4122A7`).
- Wait icons are font glyphs drawn at the text cursor: `B2` → `0xFA` (▶),
  `B3` → `0xFD` (page). Every 30 ms a counter (0–7) advances; at 3 the saved
  26×26 background is restored, at 7 the icon is drawn again (`0x414270`).

## 6. Display palette and the commands inside messages [verified]

Messages carry the same media commands as the bytecode (`3C` background,
`43` character, `70`–`7C` palette, `80`–`88` CD, `A0`–`A7` sound, …) plus a few
of their own. The original runs in 256 colours: drawing changes the back buffer
and the logical palette; what is seen depends on the *display* palette, whose
state is kept in `0x436F87`: 0 black, 1 normal, 2 white, 3 dimmed. Every palette
operation re-outputs the whole back buffer (`0x40FB30` → `0x404190(0)`).

| Code | Meaning |
|---|---|
| `70`, `76` | display = logical palette (state 1) |
| `71` | display all black (state 0) |
| `72 n` / `73 n` | fade to black / from black, n × 800 ms (`0x40F6C0` / `0x40F550`) |
| `77 n` / `78 n` | fade to white / from white, n × 800 ms |
| `7A` / `79` | dim to 2/3 / undim, 300 ms (`0x40ED00` / `0x40EFA0`) |
| `74` / `75` | save / restore the palette |
| `B7 n` | wait n × 10 ms (messages only) |
| `BD`/`BE`/`BF` `n out in` | change background / V CG / H CG (n = 0: black) with an out and an in transition, then wait 1 s and dim (`0x412C42`) |

## 7. Showing the back buffer and transitions [verified unless noted]

Drawing commands (`3C`, `41`/`42`, `43`) only draw into the back buffer
(`0x43B630`). The front buffer (`0x43487C`) is what the window shows
(`0x404190` just re-blits it). Palette commands change the colours of the
front buffer; they do not copy anything. The back buffer reaches the front
through:

| Command | Effect |
|---|---|
| `44 00 00` | copy at once (`0x418BB0`) |
| `44 02 b` | character fade using the character palettes (`0x4193A0` / `0x419820`) — approximated |
| `45 n`, and the `in` byte of `BD`–`C0` | transition `0x41A180(n)` |
| the `out` byte of `BD`–`C0` | transition to black `0x408EE0(n)`, then both buffers are cleared |

Transitions used by the scripts (in / out counts over all 993 files). In: switch at
`0x41A1CA` (table `0x41A2EC`); out: `0x408F2A` (table `0x409088`). Both force 11 (at
once) while skipping (`0x43BE70`, or `0x43C264` and `0x43BDFC`) and 0 when `0x436F84`
is set. "> 8 bpp" below means a true-colour desktop (`0x43B628` = bits per pixel),
which is what the original sees on any current Windows.

| n | In | Out |
|---|---|---|
| 0, 19–21 | black, copy, fade from black 800 ms (`0x41A370`) | fade to black 800 ms (`0x409110`; also 12, 22–29) |
| 3 | diamonds: every 32×32 cell grows a diamond from its centre (memory (16,16)); ring k = 0…32, 30 ms per step; > 8 bpp shows even k only (`0x41ABB0`) | the same in black (`0x409930`) |
| 4 | the same, column c running k = s − c, s = 0…51; > 8 bpp shows odd s only (`0x41AEB0`) | the same in black (`0x409BD0`) |
| 5, 12 | 4×4 ordered dither (offsets `0x429FA0`), 16 passes, a visible step every 2 passes, 80 ms each | 5: dither to black (`0x409E40`); 12: fade |
| 8 | wipe from the left: 16-px columns, each dithered in 16 steps, staggered by one; 56 steps of 20 ms | the same in black (`0x40A090`) |
| 9 | opens from the middle: the picture squeezed into h = level × 30 rows, black above and below; level = elapsed × 16 / 200 ms, GetTickCount (`0x41B550`) | the back buffer squeezed shut, level = (300 − elapsed) × 16 / 300 (`0x40A280`) |
| 10 | 16 passes, pass k copies x mod 16 = k; > 8 bpp shows odd passes only, 40 ms each (`0x41B730`) | the same in black (`0x40A490`) |
| 11 | at once | both buffers cleared at once (`0x40A620`) |
| 31 | copy, then wait 40 ms | fade to black 3200 ms (`0x40BC20`) |

Waits use `0x404000(t0, n)`: until GetTickCount − t0 > n × 10.

## 8. CD music [verified, disassembly of 0x401230 ff.]

**Track number.** `0x401230(n, loop)` reads `table[n]` (bytes at `0x428540`), adds 1
(`0x4012ED`, kept at `[esp+0x11]`), and adds 1 again before the play (`0x401392`):
the MCI track (TMSF) is `table[n] + 2`. Music 0 is track 2 (the 12 s logo jingle,
played once by the title code at `0x406C87`). 0–26 → tracks 2–28, 27–31 → 31–35,
32 → 29, 33 → 30. The music-room list at `0x428518` (0…26, 32, 33, 27…31) is
therefore CD order, tracks 2–35. The `_inmm.ini` beside an installed copy lists
`Track02.mp3` first, i.e. MCI track *t* → `Track<t>.mp3`.

**Playing.** Seek to the track, ask MCI for its length (MSF, `0x814` with
`MCI_TRACK`), play from the track start to that length; a looping track stops
2 s 37 f (187 frames) earlier. `0x432352` = loop flag.

**State.** `0x434D42` current number (0xFF none), `0x434880` 0 stopped / 1 playing /
2 "finish" (set by `0x401510`).

- Loop restart (`0x4011A2`, polled): only if looping, state 1, a 10-tick holdoff has
  run out and MCI mode is *stopped* (0x20D): replay the same number.
- `80 n` / `88 n` (loop / once, `0x40D627` / `0x40D6C7`): nothing if `n` is
  current. Otherwise, if something is current: `0x401510`, `0x401520`
  (fade-out), `0x401490` (stop); then `0x401230(n, loop)`.
- `81` → state 2 (`0x401510`): the current track no longer loops; it ends at its
  loop point.
- `82` → stop (`0x401490`: MCI stop, state 0, current 0xFF).
- `83 x`, `84 x` → argument skipped, nothing else.
- `85` → `0x401520`: if state ≠ 0 and something is current and the aux device
  can set the volume, 32 steps of `auxSetVolume` with a 30 ms wait each
  (`0x403FA0(3)`, ≈ 960 ms, blocking), then stop and restore the volume.
- `86` → `0x401610`: only in state 1. For a one-shot track, poll MCI mode every
  600 ms until it reports stopped; then (or at once for a looping one) stop.
- `87 n` (`0x40D692`): if `n` is current, clear the queue and turn state 2 back to
  1; otherwise queue `n` at `0x434DEC`.
- Message scene changes (BD–C0, `0x412D09` and `0x412FE9`), right after the new
  picture is loaded and before the in-effect: if state is 2, `0x401520` and then,
  if something is queued, `0x401230(queued, 1)`. The queue is cleared either
  way — a queued number without a preceding `81` is dropped.
