#ifndef TH_FORMATS_H
#define TH_FORMATS_H
#include <stdint.h>
#include <stddef.h>

/* Leaf LZSS used by LF2 and SCN (see docs/formats.md). Writes exactly `need`
 * bytes (raw, NOT yet inverted) into out; returns bytes of src consumed or -1. */
long leaf_lzss(const uint8_t *src, size_t srclen, uint8_t *out, size_t need);

typedef struct {
    int x, y, w, h;
    int trans;              /* palette index or -1 */
    int npal;
    uint8_t pal[256][3];    /* RGB */
    uint8_t *pixels;        /* w*h palette indices, top-down */
} LF2Image;

int  lf2_decode(const uint8_t *d, size_t len, LF2Image *img);
void lf2_free(LF2Image *img);

/* LFG ("LEAFCODE", 16 colours, 0x41D700). tbl = the 256-byte table at 0x428EF8
 * of LVNS3.EXE. Pixels are 0..15; x, y include the image's own offset. */
int  lfg_decode(const uint8_t *d, size_t len, const uint8_t *tbl, LF2Image *img);

/* SCN: list of blocks; each block = list of entries. */
typedef struct {
    int nentries;
    const uint8_t **entry;
    int *entry_len;
    uint8_t *data;          /* decompressed + inverted block */
    int len;
} ScnBlock;

typedef struct {
    int nblocks;
    ScnBlock block[4];
} Scn;

int  scn_decode(const uint8_t *d, size_t len, Scn *s);
void scn_free(Scn *s);

#endif
