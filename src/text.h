#ifndef TH_TEXT_H
#define TH_TEXT_H
#include <stdint.h>

/* Draws one glyph (0-based index into the 24x24 font) at x,y. */
typedef void (*GlyphFn)(void *ctx, int glyph, int x, int y);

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
} TextState;

void text_begin(TextState *t, const uint8_t *msg, int len);
/* Runs until a wait code (B2 -> TEXT_WAIT, B3 -> TEXT_PAGE) or the end (AF).
 * With one_char set it also returns TEXT_CHAR after each drawn character. */
int  text_run(TextState *t, int one_char);

#endif
