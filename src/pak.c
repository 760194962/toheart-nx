/* LEAFPACK archive (ToHeart LVNS3DAT.PAK / LVNS3SCN.PAK).
 *
 *   0x00 "LEAFPACK", 0x08 u16 count, file data from 0x0A,
 *   last count*24 bytes: table {name[8] ext[3] pad u32 off u32 size u32 next}.
 * Table and every file are encrypted as plain[i] = enc[i] - key[i % 11],
 * i restarting at 0 for the table and for each file.
 *
 * The key is not stored here: it is recovered from known plaintext in the
 * first two table entries (entry 0 starts at 0x0A, pad bytes are 0, and the
 * first two sizes/offsets are < 64 KiB), then checked against the table.
 */
#include "pak.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static uint8_t *read_file(const char *path, size_t *len) {
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    uint8_t *buf = malloc(n > 0 ? n : 1);
    if (buf && fread(buf, 1, n, f) != (size_t)n) { free(buf); buf = NULL; }
    fclose(f);
    if (buf) *len = (size_t)n;
    return buf;
}

static void derive_key(const uint8_t *t, uint8_t *k) {
#define SETK(pos, plain) k[(pos) % 11] = (uint8_t)(t[pos] - (plain))
    SETK(11, 0); SETK(12, 0x0A); SETK(13, 0); SETK(14, 0); SETK(15, 0);
    SETK(18, 0); SETK(19, 0); SETK(35, 0); SETK(38, 0); SETK(39, 0);
    uint8_t lo = (uint8_t)(t[36] - k[36 % 11]);
    uint8_t hi = (uint8_t)(t[37] - k[37 % 11]);
    SETK(20, lo); SETK(21, hi);
#undef SETK
}

int pak_open(Pak *p, const char *path) {
    size_t len = 0;
    uint8_t *data = read_file(path, &len);
    if (!data) { memset(p, 0, sizeof *p); return -1; }
    return pak_open_mem(p, data, len);
}

int pak_open_mem(Pak *p, uint8_t *data, size_t len) {
    memset(p, 0, sizeof *p);
    p->data = data;
    p->len = len;
    if (p->len < 10 + 48 || memcmp(p->data, "LEAFPACK", 8) != 0) return -2;
    p->count = p->data[8] | (p->data[9] << 8);
    size_t tlen = (size_t)p->count * 24;
    if (tlen > p->len - 10) return -2;
    const uint8_t *t = p->data + p->len - tlen;
    derive_key(t, p->key);

    p->entries = calloc(p->count, sizeof(PakEntry));
    uint32_t expect = 10;
    for (int i = 0; i < p->count; i++) {
        uint8_t e[24];
        for (int j = 0; j < 24; j++)
            e[j] = (uint8_t)(t[i * 24 + j] - p->key[(i * 24 + j) % 11]);
        PakEntry *pe = &p->entries[i];
        int n = 0;
        for (int j = 0; j < 8 && e[j] != ' '; j++) pe->name[n++] = (char)e[j];
        if (e[8] != ' ') {
            pe->name[n++] = '.';
            for (int j = 8; j < 11 && e[j] != ' '; j++) pe->name[n++] = (char)e[j];
        }
        pe->name[n] = 0;
        pe->offset = e[12] | e[13] << 8 | e[14] << 16 | (uint32_t)e[15] << 24;
        pe->size   = e[16] | e[17] << 8 | e[18] << 16 | (uint32_t)e[19] << 24;
        /* sanity check: files are packed back to back */
        if (pe->offset != expect || pe->offset + pe->size > p->len - tlen) return -3;
        expect = pe->offset + pe->size;
    }
    return 0;
}

void pak_close(Pak *p) {
    free(p->data);
    free(p->entries);
    memset(p, 0, sizeof *p);
}

int pak_find(const Pak *p, const char *name) {
    for (int i = 0; i < p->count; i++)
        if (strcasecmp(p->entries[i].name, name) == 0) return i;
    return -1;
}

uint8_t *pak_read(const Pak *p, int i, size_t *len) {
    if (i < 0 || i >= p->count) return NULL;
    const PakEntry *e = &p->entries[i];
    uint8_t *out = malloc(e->size ? e->size : 1);
    const uint8_t *src = p->data + e->offset;
    for (uint32_t j = 0; j < e->size; j++)
        out[j] = (uint8_t)(src[j] - p->key[j % 11]);
    if (len) *len = e->size;
    return out;
}

uint8_t *pak_read_name(const Pak *p, const char *name, size_t *len) {
    return pak_read(p, pak_find(p, name), len);
}
