/* Message interpreter, following LVNS3.EXE (1997) at 0x4122C9-0x4136A8.
 *
 * Stream of bytes: b < 0x20 -> 2-byte big-endian character (value - 1 = glyph),
 * 0xAF -> end of message, anything else -> control code. Control codes the
 * original does not handle are ignored, exactly like the original.
 * Layout: 24 px per character, 30 px per line, wrap at x >= 592 unless the
 * character is in the kinsoku table (then it may hang until x < 616).
 *
 * Only layout and waits are implemented so far; embedded script commands
 * (0x3C-0xA8 range inside text) are skipped with their argument lengths.
 */
#include "text.h"
#include <stddef.h>

#define CHAR_W 24
#define LINE_H 30
#define WRAP_X 0x250
#define HANG_X 0x268

/* argument bytes after each control code (from the handlers' pointer arithmetic) */
static const uint8_t ARGS[256] = {
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 0, 1,
    1, 1, 1, 3, 2, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 2, 2, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 1, 1, 0, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0,
    1, 0, 0, 1, 1, 0, 0, 1, 1, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    1, 0, 2, 0, 1, 1, 0, 2, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 0, 1, 1, 1, 1, 0, 1, 2, 0, 1, 3, 3, 3,
    3, 3, 3, 3, 6, 3, 3, 0, 2, 0, 0, 0, 2, 0, 2, 1,
    0, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1,
    1, 1, 1, 1, 1, 0, 1, 1, 1, 1, 1, 1, 0, 1, 1, 1,
    1, 1, 1, 1, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
};

/* characters allowed to hang past the wrap point (0x4279F8, 37 entries) */
static const uint16_t KINSOKU[37] = {
    228, 230, 232, 239, 240, 241, 242, 243, 244, 245, 234, 233, 237, 238, 236, 247,
    135, 136, 137, 138, 139, 140, 141, 142, 143, 216, 217, 218, 219, 220, 221, 222,
    223, 224, 255, 256, 257,
};

void text_begin(TextState *t, const uint8_t *msg, int len) {
    t->p = msg;
    t->end = msg + len;
}

static void newline(TextState *t) {
    t->y += LINE_H;
    t->x = t->margin;
}

static void put_char(TextState *t, unsigned v) {
    t->wrapped = 0;
    if (t->x >= WRAP_X) {
        int hang = 0;
        if (t->x < HANG_X)
            for (int i = 0; i < 37; i++)
                if (KINSOKU[i] == v) { hang = 1; break; }
        if (!hang) { t->wrapped = 1; newline(t); }
    }
    if (v == 0x1FFF) v = 0;
    if (v) t->glyph(t->ctx, (int)v - 1, t->x, t->y);
    t->x += CHAR_W;
    if (t->x >= HANG_X) { t->wrapped = 1; newline(t); }
}

int text_run(TextState *t) {
    while (t->p < t->end) {
        uint8_t b = *t->p++;
        if (b == 0xAF) return TEXT_END;
        if (b < 0x20) {
            if (t->p >= t->end) break;
            put_char(t, ((unsigned)b << 8) | *t->p++);
            continue;
        }
        switch (b) {
        case 0xB0: if (!t->wrapped) newline(t); break;
        case 0xB1: t->x = 0; if (!t->wrapped) t->y += LINE_H; break;
        case 0xB2: return TEXT_WAIT;
        case 0xB3: return TEXT_PAGE;
        case 0xFF:
            /* "FF xx" is a 2-byte unit in the data (FF FF, FF E5, FF 95 ...): treating
             * it so drops unknown codes in all 993 scripts from 18906 to 74.
             * Where LVNS3.EXE consumes it is not located yet. */
            if (t->p < t->end) t->p++;
            break;
        default:
            t->p += ARGS[b];
            if (t->p > t->end) t->p = t->end;
            break;
        }
    }
    return TEXT_END;
}
