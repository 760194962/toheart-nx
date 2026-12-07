/* CUE/BIN reader: data track (ISO9660 root directory) and CD-DA tracks.
 *
 * Handles one BIN with all tracks (MODE1/2048 data followed by AUDIO, as in
 * the common 1997 ToHeart rip) and one file per track (redump). Positions in
 * a cue are file sectors; byte offsets are worked out per track because the
 * data and audio sectors can have different sizes in the same file. PREGAP
 * frames are not in the file but still count towards disc addresses, which
 * is what Windows MCI track lengths are based on.
 */
#include "disc.h"
#include <ctype.h>
#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#ifdef _WIN32
#define SEEK64(f, o) _fseeki64((f), (long long)(o), SEEK_SET)
#define TELL64(f) _ftelli64(f)
#else
#include <sys/types.h>
#define SEEK64(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#define TELL64(f) ftello(f)
#endif

static FILE *open_ci(const char *dir, const char *name, char *out, size_t outsz) {
    snprintf(out, outsz, "%s%s", dir, name);
    FILE *f = fopen(out, "rb");
    if (f) return f;
    /* the cue may spell the name in another case (IMAGE.BIN vs image.bin) */
    DIR *dp = opendir(dir[0] ? dir : ".");
    if (!dp) return NULL;
    struct dirent *e;
    while ((e = readdir(dp)) != NULL) {
        if (strcasecmp(e->d_name, name) == 0) {
            snprintf(out, outsz, "%s%s", dir, e->d_name);
            f = fopen(out, "rb");
            break;
        }
    }
    closedir(dp);
    return f;
}

static int64_t msf(const char *s) {
    int m = 0, sec = 0, fr = 0;
    if (sscanf(s, "%d:%d:%d", &m, &sec, &fr) != 3) return -1;
    return ((int64_t)m * 60 + sec) * 75 + fr;
}

static int64_t file_size(FILE *f) {
    fseek(f, 0, SEEK_END);
    return (int64_t)TELL64(f);
}

int disc_open(Disc *d, const char *cue_path) {
    memset(d, 0, sizeof *d);
    FILE *cf = fopen(cue_path, "rb");
    if (!cf) return -1;

    char dir[1024];
    snprintf(dir, sizeof dir, "%s", cue_path);
    char *slash = strrchr(dir, '/');
    char *bs = strrchr(dir, '\\');
    if (bs && (!slash || bs > slash)) slash = bs;
    if (slash) slash[1] = 0; else dir[0] = 0;

    int64_t idx0[DISC_MAX_TRACKS];
    char line[1200];
    int cur_file = -1;
    DiscTrack *t = NULL;
    while (fgets(line, sizeof line, cf)) {
        char *p = line;
        while (isspace((unsigned char)*p)) p++;
        if (strncasecmp(p, "FILE", 4) == 0) {
            char name[1024] = {0};
            char *q = strchr(p, '"');
            if (q) {
                char *e = strchr(q + 1, '"');
                if (!e) continue;
                snprintf(name, sizeof name, "%.*s", (int)(e - q - 1), q + 1);
            } else if (sscanf(p + 4, "%1023s", name) != 1) continue;
            if (d->nfiles >= DISC_MAX_TRACKS) break;
            FILE *f = open_ci(dir, name, d->files[d->nfiles], sizeof d->files[0]);
            if (!f) { fclose(cf); return -2; }
            fclose(f);
            cur_file = d->nfiles++;
        } else if (strncasecmp(p, "TRACK", 5) == 0) {
            if (cur_file < 0 || d->n >= DISC_MAX_TRACKS) continue;
            char mode[32] = {0};
            int num = 0;
            sscanf(p + 5, "%d %31s", &num, mode);
            t = &d->t[d->n];
            idx0[d->n] = -1;
            d->n++;
            t->num = num; t->file = cur_file; t->idx1 = -1;
            if (strcasecmp(mode, "AUDIO") == 0)            { t->audio = 1; t->ssize = 2352; t->skip = 0; }
            else if (strcasecmp(mode, "MODE1/2048") == 0)  { t->ssize = 2048; t->skip = 0; }
            else if (strcasecmp(mode, "MODE1/2352") == 0)  { t->ssize = 2352; t->skip = 16; }
            else if (strcasecmp(mode, "MODE2/2352") == 0)  { t->ssize = 2352; t->skip = 24; }
            else if (strcasecmp(mode, "MODE2/2336") == 0)  { t->ssize = 2336; t->skip = 8; }
            else { fclose(cf); return -3; }
        } else if (strncasecmp(p, "INDEX", 5) == 0 && t) {
            int n = -1;
            char pos[32] = {0};
            sscanf(p + 5, "%d %31s", &n, pos);
            if (n == 0) idx0[d->n - 1] = msf(pos);
            if (n == 1) t->idx1 = msf(pos);
        } else if (strncasecmp(p, "PREGAP", 6) == 0 && t) {
            char pos[32] = {0};
            sscanf(p + 6, "%31s", pos);
            int64_t g = msf(pos);
            if (g > 0) t->pregap = (int)g;
        }
    }
    fclose(cf);
    if (d->n == 0) return -4;

    /* byte offsets and extents within each file */
    int64_t filebase = 0, gaps = 0;
    for (int f = 0; f < d->nfiles; f++) {
        FILE *fp = fopen(d->files[f], "rb");
        int64_t fsize = fp ? file_size(fp) : 0;
        if (fp) fclose(fp);
        DiscTrack *prev = NULL;
        int64_t file_len = 0;
        for (int i = 0; i < d->n; i++) {
            DiscTrack *k = &d->t[i];
            if (k->file != f) continue;
            if (k->idx1 < 0) return -5;
            k->begin = idx0[i] >= 0 ? idx0[i] : k->idx1;
            if (prev) {
                k->boff = prev->boff + (uint64_t)(k->begin - prev->begin) * prev->ssize;
                prev->fend = k->begin;
            } else {
                k->boff = (uint64_t)k->begin * k->ssize;
            }
            gaps += k->pregap;
            k->lba = filebase + k->idx1 + gaps;
            prev = k;
        }
        if (prev) {
            int64_t rest = fsize > (int64_t)prev->boff ? (fsize - (int64_t)prev->boff) / prev->ssize : 0;
            prev->fend = prev->begin + rest;
            file_len = prev->fend;
        }
        filebase += file_len;
    }
    d->leadout = filebase + gaps;
    return 0;
}

static const DiscTrack *find(const Disc *d, int num) {
    for (int i = 0; i < d->n; i++) if (d->t[i].num == num) return &d->t[i];
    return NULL;
}

int disc_read_data(const Disc *d, uint32_t lba, uint32_t count, uint8_t *out) {
    const DiscTrack *t = &d->t[0];
    if (t->audio) return -1;
    if ((int64_t)lba + count > t->fend - t->idx1) return -1;
    FILE *f = fopen(d->files[t->file], "rb");
    if (!f) return -1;
    int rc = 0;
    uint64_t base = t->boff + (uint64_t)(t->idx1 - t->begin) * t->ssize;
    if (t->ssize == 2048) {
        if (SEEK64(f, base + (uint64_t)lba * 2048) != 0 ||
            fread(out, 2048, count, f) != count) rc = -1;
    } else {
        for (uint32_t i = 0; i < count && rc == 0; i++) {
            if (SEEK64(f, base + (uint64_t)(lba + i) * t->ssize + t->skip) != 0 ||
                fread(out + (size_t)i * 2048, 2048, 1, f) != 1) rc = -1;
        }
    }
    fclose(f);
    return rc;
}

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

uint8_t *disc_read_file(const Disc *d, const char *name, size_t *len) {
    uint8_t pvd[2048];
    if (disc_read_data(d, 16, 1, pvd) != 0 || memcmp(pvd + 1, "CD001", 5) != 0) return NULL;
    uint32_t ext = le32(pvd + 156 + 2), size = le32(pvd + 156 + 10);
    uint32_t secs = (size + 2047) / 2048;
    uint8_t *dirb = malloc((size_t)secs * 2048);
    if (!dirb || disc_read_data(d, ext, secs, dirb) != 0) { free(dirb); return NULL; }

    uint8_t *res = NULL;
    size_t nlen = strlen(name);
    for (uint32_t i = 0; i < size; ) {
        uint8_t l = dirb[i];
        if (l == 0) { i = (i / 2048 + 1) * 2048; continue; }
        const uint8_t *r = dirb + i;
        int nl = r[32];
        const char *nm = (const char *)r + 33;
        int cmp = nl;
        for (int j = 0; j < nl; j++) if (nm[j] == ';') { cmp = j; break; }
        if (!(r[25] & 2) && (size_t)cmp == nlen && strncasecmp(nm, name, nlen) == 0) {
            uint32_t fe = le32(r + 2), fs = le32(r + 10);
            uint32_t fsec = (fs + 2047) / 2048;
            res = malloc((size_t)fsec * 2048 + 1);
            if (res && disc_read_data(d, fe, fsec, res) != 0) { free(res); res = NULL; }
            if (res && len) *len = fs;
            break;
        }
        i += l;
    }
    free(dirb);
    return res;
}

int disc_audio(const Disc *d, int num, const char **path, uint64_t *off,
               uint64_t *stored, uint64_t *total) {
    const DiscTrack *t = find(d, num);
    if (!t || !t->audio) return -1;
    const DiscTrack *next = NULL;
    for (int i = 0; i < d->n; i++) if (&d->t[i] == t && i + 1 < d->n) next = &d->t[i + 1];
    int64_t end = next ? next->lba : d->leadout;
    *path = d->files[t->file];
    *off = t->boff + (uint64_t)(t->idx1 - t->begin) * 2352;
    *stored = (uint64_t)(t->fend - t->idx1) * 588;
    *total = (uint64_t)(end - t->lba) * 588;
    if (*total < *stored) *stored = *total;
    return 0;
}
