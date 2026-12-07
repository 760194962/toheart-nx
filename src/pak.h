#ifndef TH_PAK_H
#define TH_PAK_H
#include <stdint.h>
#include <stddef.h>

typedef struct {
    char name[13];
    uint32_t offset, size;
} PakEntry;

typedef struct {
    uint8_t *data;      /* whole file, still encrypted */
    size_t len;
    uint8_t key[11];
    int count;
    PakEntry *entries;
} Pak;

int  pak_open(Pak *p, const char *path);
int  pak_open_mem(Pak *p, uint8_t *data, size_t len);   /* takes ownership of malloc'd data */
void pak_close(Pak *p);
int  pak_find(const Pak *p, const char *name);
/* Returns malloc'd decrypted copy of entry i, *len set. */
uint8_t *pak_read(const Pak *p, int i, size_t *len);
uint8_t *pak_read_name(const Pak *p, const char *name, size_t *len);

#endif
