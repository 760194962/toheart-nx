#ifndef TH_DISC_H
#define TH_DISC_H
#include <stdint.h>
#include <stddef.h>

/* A CD image described by a .cue sheet: one BIN holding every track, or one
 * file per track (redump style). Track 1 is the ISO9660 data track, the rest
 * are CD-DA. */

#define DISC_MAX_TRACKS 99

typedef struct {
    int num, audio;
    int ssize, skip;        /* bytes per sector in the file, user-data offset */
    int file;               /* index into Disc.files */
    int64_t begin;          /* file sector where this track's data starts (INDEX 00 or 01) */
    int64_t idx1;           /* file sector of INDEX 01 */
    int64_t fend;           /* file sector where the track's data ends */
    uint64_t boff;          /* byte offset of `begin` in the file */
    int64_t lba;            /* absolute disc address of INDEX 01 */
    int pregap;             /* PREGAP frames not stored in the file */
} DiscTrack;

typedef struct {
    char files[DISC_MAX_TRACKS][1024];
    int nfiles;
    DiscTrack t[DISC_MAX_TRACKS];
    int n;
    int64_t leadout;        /* absolute address after the last track */
} Disc;

int disc_open(Disc *d, const char *cue_path);   /* 0 = ok */

/* Reads 2048-byte user-data sectors of track 1, counted from its INDEX 01. */
int disc_read_data(const Disc *d, uint32_t lba, uint32_t count, uint8_t *out);

/* A file from the root directory of the data track; malloc'd, NULL if absent. */
uint8_t *disc_read_file(const Disc *d, const char *name, size_t *len);

/* Where audio track `num` lives: path, byte offset of INDEX 01, how many
 * stereo frames are stored there, and how long the track is as Windows MCI
 * reports it (INDEX 01 to the next track's INDEX 01, in 44.1 kHz frames).
 * Frames beyond the stored ones are silence (an unstored pregap). */
int disc_audio(const Disc *d, int num, const char **path, uint64_t *off,
               uint64_t *stored_frames, uint64_t *total_frames);

#endif
