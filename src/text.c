/* Message interpreter, following LVNS3.EXE (1997) at 0x4122C9-0x4136A8.
 *
 * Stream of bytes: b < 0x20 -> 2-byte big-endian character (value - 1 = glyph),
 * 0xAF -> end of message, anything else -> control code. Control codes the
 * original does not handle are ignored, exactly like the original.
 * Layout: 24 px per character, 30 px per line, wrap at x >= 592 unless the
 * character is in the kinsoku table (then it may hang until x < 616).
 *
 * Layout, colours, speed, names and waits are handled here; every other
 * control code goes to t->ctrl with a pointer to its arguments.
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
    3, 3, 3, 3, 6, 9, 9, 0, 2, 0, 0, 0, 2, 0, 2, 1,     /* C5, C6: three {slot hi lo} */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,     /* D1-F2: names, no arguments */
    0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0, 0,
    0, 0, 0, 1, 0, 1, 1, 1, 1, 0, 0, 0, 0, 0, 0, 0,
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

/* control codes after which the original sets its "typing" flag again (v3 = 1) */
static int visual(int b) {
    switch (b) {
    case 0x3F: case 0x40: case 0x41: case 0x42: case 0x43: case 0x45: case 0x46:
    case 0x70: case 0x71: case 0x72: case 0x73: case 0x74: case 0x75: case 0x76:
    case 0x77: case 0x78: case 0x79: case 0x7A: case 0x7B: case 0x7C:
    case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF: case 0xC0: case 0xC1:
    case 0xC2: case 0xC3: case 0xC4: case 0xC5: case 0xC6: case 0xCA: case 0xCB:
    case 0xCD: case 0xCE: case 0xCF: case 0xF5: case 0xF6: case 0xF8:
        return 1;
    }
    return 0;
}

static int put_char(TextState *t, unsigned v) {
    int drawn = 0;
    t->wrapped = 0;
    if (t->x >= WRAP_X) {
        int hang = 0;
        if (t->x < HANG_X)
            for (int i = 0; i < 37; i++)
                if (KINSOKU[i] == v) { hang = 1; break; }
        if (!hang) { t->wrapped = 1; newline(t); }
    }
    if (v == 0x1FFF) v = 0;
    if (v) { t->glyph(t->ctx, (int)v - 1, t->x, t->y, t->colour, t->shadow); drawn = 1; }
    t->x += CHAR_W;
    if (t->x >= HANG_X) { t->wrapped = 1; newline(t); }
    return drawn;
}

int text_run(TextState *t, int one_char) {
    while (t->p < t->end) {
        uint8_t b = *t->p++;
        if (b == 0xAF) return TEXT_END;
        if (b < 0x20) {
            if (t->p >= t->end) break;
            if (put_char(t, ((unsigned)b << 8) | *t->p++) && one_char) return TEXT_CHAR;
            continue;
        }
        /* names: D1-D6, D8-DD, DF-E4, E6-EB, ED-F2 = name 0..4, glyph 0..5 */
        if (b >= 0xD1 && b <= 0xF2 && (b - 0xD1) % 7 != 6) {
            unsigned v = t->names ? t->names[(b - 0xD1) / 7 * 6 + (b - 0xD1) % 7] : 0xFFFF;
            if (v != 0xFFFF && put_char(t, v) && one_char) return TEXT_CHAR;
            continue;
        }
        switch (b) {
        case 0xB0: if (!t->wrapped) newline(t); break;
        case 0xB1: t->x = 0; if (!t->wrapped) t->y += LINE_H; break;
        case 0xB2: t->typing = 1; return TEXT_WAIT;
        case 0xB3: t->typing = 1; return TEXT_PAGE;
        case 0xB4: case 0xB5: {                          /* 0x412998 ff.: n < 8 -> 0xE4 + n, else 0xE5 */
            if (t->p >= t->end) return TEXT_END;
            int n = *t->p++, c = n < 8 ? 0xE4 + n : 0xE5;
            if (b == 0xB4) t->colour = c; else t->shadow = c;
            break;
        }
        case 0xB6: if (t->p < t->end) t->speed = *t->p++; break;
        case 0xB7: {                                     /* wait n x 10 ms, only while typing */
            if (t->p >= t->end) return TEXT_END;
            int n = *t->p++;
            if (t->typing && n) { t->pause_ms = n * 10; return TEXT_PAUSE; }
            break;
        }
        case 0xB8: t->noskip = 1; break;
        case 0xC7: t->noskip = 0; break;
        case 0xB9: if (t->p < t->end) { t->x = t->margin = *t->p++ * 8; } break;
        case 0xBA: if (t->p + 2 <= t->end) { t->y = t->p[0] | t->p[1] << 8; t->p += 2; } break;
        default: {
            int ms = 0;
            if (t->ctrl && t->p + ARGS[b] <= t->end) ms = t->ctrl(t->ctx, b, t->p);
            t->p += ARGS[b];
            if (t->p > t->end) t->p = t->end;
            if (visual(b)) t->typing = 1;
            if (ms > 0) { t->pause_ms = ms; return TEXT_PAUSE; }
            break;
        }
        }
    }
    return TEXT_END;
}
