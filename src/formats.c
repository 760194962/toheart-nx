#include "formats.h"
#include <stdlib.h>
#include <string.h>

long leaf_lzss(const uint8_t *src, size_t srclen, uint8_t *out, size_t need) {
    uint8_t ring[4096];
    /* The window starts as 0xFF (= 0x00 after the final inversion). With 0 here,
     * 276 of 522 LF2 images get stray pixels and SCN text gets bogus 0xFF bytes. */
    memset(ring, 0xFF, sizeof ring);
    unsigned r = 0xFEE;
    size_t i = 0, o = 0;
    while (o < need) {
        if (i >= srclen) return -1;
        uint8_t flags = src[i++];
        for (int b = 7; b >= 0 && o < need; b--) {
            if (!((flags >> b) & 1)) {
                if (i >= srclen) return -1;
                uint8_t c = src[i++];
                out[o++] = c; ring[r] = c; r = (r + 1) & 0xFFF;
            } else {
                if (i + 1 >= srclen) return -1;
                uint8_t a = src[i] ^ 0xFF, hb = src[i + 1] ^ 0xFF;
                i += 2;
                unsigned pos = (a >> 4) | ((unsigned)hb << 4);
                unsigned n = (a & 0x0F) + 3;
                for (unsigned k = 0; k < n && o < need; k++) {
                    uint8_t c = ring[(pos + k) & 0xFFF];
                    out[o++] = c; ring[r] = c; r = (r + 1) & 0xFFF;
                }
            }
        }
    }
    return (long)i;
}

static unsigned u16le(const uint8_t *p) { return p[0] | (p[1] << 8); }
static unsigned long u32le(const uint8_t *p) {
    return p[0] | (p[1] << 8) | ((unsigned long)p[2] << 16) | ((unsigned long)p[3] << 24);
}

int lf2_decode(const uint8_t *d, size_t len, LF2Image *img) {
    memset(img, 0, sizeof *img);
    if (len < 0x18 || memcmp(d, "LEAF256", 8) != 0) return -1;
    img->x = u16le(d + 8);  img->y = u16le(d + 10);
    img->w = u16le(d + 12); img->h = u16le(d + 14);
    unsigned doff = u16le(d + 16), trans = u16le(d + 18);
    img->npal = u16le(d + 22);
    img->trans = trans == 0xFFFF ? -1 : (int)trans;
    if (img->npal > 256 || 0x18 + (size_t)img->npal * 3 > len || doff > len) return -1;
    for (int i = 0; i < img->npal; i++) {          /* stored B, G, R */
        img->pal[i][0] = d[0x18 + i * 3 + 2];
        img->pal[i][1] = d[0x18 + i * 3 + 1];
        img->pal[i][2] = d[0x18 + i * 3 + 0];
    }
    size_t n = (size_t)img->w * img->h;
    uint8_t *raw = malloc(n ? n : 1);
    if (leaf_lzss(d + doff, len - doff, raw, n) < 0) { free(raw); return -1; }
    img->pixels = malloc(n ? n : 1);
    for (int y = 0; y < img->h; y++)                /* rows stored bottom-up */
        for (int x = 0; x < img->w; x++)
            img->pixels[y * img->w + x] = 255 - raw[(size_t)(img->h - 1 - y) * img->w + x];
    free(raw);
    return 0;
}

void lf2_free(LF2Image *img) { free(img->pixels); img->pixels = NULL; }

int scn_decode(const uint8_t *d, size_t len, Scn *s) {
    memset(s, 0, sizeof *s);
    size_t p = 16;
    while (p + 4 <= len && s->nblocks < 4) {
        unsigned long n = u32le(d + p);
        if (n == 0 || n > 0x100000) break;
        ScnBlock *b = &s->block[s->nblocks];
        b->data = malloc(n);
        long used = leaf_lzss(d + p + 4, len - p - 4, b->data, n);
        if (used < 0) { free(b->data); b->data = NULL; return -1; }
        for (unsigned long i = 0; i < n; i++) b->data[i] ^= 0xFF;
        b->len = (int)n;
        int cnt = (int)u16le(b->data);
        if (2 + cnt * 2 > b->len) cnt = 0;
        b->nentries = cnt;
        b->entry = calloc(cnt ? cnt : 1, sizeof *b->entry);
        b->entry_len = calloc(cnt ? cnt : 1, sizeof *b->entry_len);
        for (int i = 0; i < cnt; i++) {
            int off = (int)u16le(b->data + 2 + i * 2);
            int end = i + 1 < cnt ? (int)u16le(b->data + 4 + i * 2) : b->len;
            if (off > b->len) off = b->len;
            if (end > b->len || end < off) end = off;
            b->entry[i] = b->data + off;
            b->entry_len[i] = end - off;
        }
        s->nblocks++;
        p = (p + 4 + (size_t)used + 15) & ~(size_t)15;  /* blocks are 16-byte aligned */
    }
    return s->nblocks ? 0 : -1;
}

void scn_free(Scn *s) {
    for (int i = 0; i < s->nblocks; i++) {
        free(s->block[i].data);
        free(s->block[i].entry);
        free(s->block[i].entry_len);
    }
    memset(s, 0, sizeof *s);
}

int lfg_decode(const uint8_t *d, size_t len, const uint8_t *tbl, LF2Image *img) {
    memset(img, 0, sizeof *img);
    if (len < 0x30 || memcmp(d, "LEAFCODE", 8) != 0 || !tbl) return -1;
    for (int i = 0; i < 16; i++)
        for (int k = 0; k < 3; k++) {
            int n = i * 3 + k, c = d[8 + n / 2];
            img->pal[i][k] = (uint8_t)(((n & 1) ? c & 15 : c >> 4) * 255 / 15);
        }
    img->npal = 16;
    int x0 = (int16_t)(d[0x20] | d[0x21] << 8), y0 = (int16_t)(d[0x22] | d[0x23] << 8);
    int x1 = (int16_t)(d[0x24] | d[0x25] << 8), y1 = (int16_t)(d[0x26] | d[0x27] << 8);
    img->trans = d[0x29];
    uint32_t size = d[0x2C] | d[0x2D] << 8 | d[0x2E] << 16 | (uint32_t)d[0x2F] << 24;
    img->x = x0 * 8; img->y = y0; img->w = (x1 - x0) * 8 + 8; img->h = y1 - y0 + 1;
    if (img->w <= 0 || img->h <= 0 || size > (uint32_t)(img->w * img->h)) return -1;
    img->pixels = calloc((size_t)img->w * img->h, 1);
    uint8_t ring[4096] = {0};
    int ri = 0xFEE, cx = 0, cy = 0;
    uint32_t n = 0;
    size_t p = 0x30;
#define PUT(v) do { uint8_t b_ = (v); ring[ri] = b_; ri = (ri + 1) & 0xFFF; \
        img->pixels[cy * img->w + cx] = b_ >> 4; img->pixels[cy * img->w + cx + 1] = b_ & 15; \
        if (++cy == img->h) { cy = 0; cx += 2; } n++; } while (0)
    while (n < size && p < len) {
        int flags = d[p++];
        for (int bit = 0; bit < 8 && n < size && p < len; bit++) {
            if (flags & (0x80 >> bit)) PUT(tbl[d[p++]]);
            else {
                if (p + 1 >= len) break;
                int v = d[p] | d[p + 1] << 8, pos = v >> 4, cnt = (v & 15) + 3;
                p += 2;
                for (int i = 0; i < cnt && n < size; i++) { PUT(ring[pos]); pos = (pos + 1) & 0xFFF; }
            }
        }
    }
#undef PUT
    return 0;
}
