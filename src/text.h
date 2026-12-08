#ifndef TH_TEXT_H
#define TH_TEXT_H
#include <stdint.h>

/* Draws one glyph (0-based index into the 24x24 font) at x,y in palette colours
 * (0xE4.. text colours; -1 = none) for the text and its shadow at (+2,+2). */
typedef void (*GlyphFn)(void *ctx, int glyph, int x, int y, int colour, int shadow);

enum { TEXT_RUN, TEXT_WAIT, TEXT_PAGE, TEXT_END, TEXT_CHAR, TEXT_PAUSE };

typedef struct {
    const uint8_t *p, *end;
    int x, y;
    int margin;
    int wrapped;        /* set by an automatic line wrap; suppresses the next B0/B1 */
    GlyphFn glyph;
    /* control codes other than layout/waits, with a pointer to their arguments;
     * returns milliseconds to pause (text_run then returns TEXT_PAUSE) */
    int (*ctrl)(void *ctx, int code, const uint8_t *args);
    int pause_ms;
    void *ctx;
    /* state the original keeps in msg_run (0x4121A0) */
    int colour, shadow;     /* B4 / B5: palette index, 0xE5 / 0xE4 at the start */
    int speed;              /* B6: x 10 ms per character (byte 0x434878 at the start) */
    int noskip;             /* B8 sets, C7 clears: a click does not end the typing */
    int typing;             /* 0 once a click ended the typing; set again by visual codes */
    const uint16_t *names;  /* 5 names x 6 glyph values (0xFFFF unused), codes D1-F2 */
} TextState;

void text_begin(TextState *t, const uint8_t *msg, int len);
/* Runs until a wait code (B2 -> TEXT_WAIT, B3 -> TEXT_PAGE) or the end (AF).
 * With one_char set it also returns TEXT_CHAR after each drawn character. */
int  text_run(TextState *t, int one_char);

#endif
