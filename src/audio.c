/* Audio: CD music and the sound-effect buffer, mixed with SDL audio.
 *
 * CD music follows LVNS3.EXE's MCI code (0x401230):
 *  - a track is played from its start "to" its MCI length; for a looping
 *    track the end is cut 2 s 37 frames (187 CD frames) early (0x4013AB),
 *    and a poll restarts it once the drive reports "stopped" (0x4011A2);
 *  - the MCI length runs from INDEX 01 to the next track's INDEX 01, so on
 *    a CD image the cut lands in the next track's pregap, as on the drive.
 *    The mp3 rips made for _inmm are padded with ~2.5 s of silence for the
 *    same reason, so the same cut applies to them.
 */
#include "audio.h"
#include "disc.h"
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define DR_MP3_IMPLEMENTATION
#include "third_party/dr_mp3.h"

#ifdef _WIN32
#define SEEK64(f, o) _fseeki64((f), (long long)(o), SEEK_SET)
#else
#include <sys/types.h>
#define SEEK64(f, o) fseeko((f), (off_t)(o), SEEK_SET)
#endif

#define RATE 44100
#define LOOP_TRIM_FRAMES ((uint64_t)187 * RATE / 75)

static SDL_AudioDeviceID dev;
static char music_dir[1024];
static const Disc *disc;

typedef struct {
    int track;                          /* -1 = none */
    int loop;                           /* restart at the end */
    int cut;                            /* end 187 frames early (played as a loop) */
    int playing;
    int raw;                            /* CD-DA from the image, else mp3 */
    drmp3 mp3;
    FILE *rf;
    uint64_t roff, rstored;             /* byte offset, frames stored in the file */
    uint64_t total, pos, loop_end;
} Src;

static Src mu = { .track = -1 }, nx = { .track = -1 };
static int fade_total, fade_left;       /* frames; 0 = no fade */
static int nx_ready;                    /* start nx when the fade ends */
static int nx_delay;                    /* frames of silence before nx when nothing was playing */

static struct {
    int16_t *pcm;                       /* 22050 Hz mono */
    size_t len;
    int playing, loops_left;            /* -1 endless */
    double pos;                         /* in source samples */
    int fadein_total, fadein_done;      /* frames at 44100 */
    int fade_total, fade_left;
} se;

static void src_close(Src *s) {
    if (s->track >= 0) { if (s->raw) fclose(s->rf); else drmp3_uninit(&s->mp3); }
    s->track = -1; s->playing = 0;
}

static void src_rewind(Src *s) {
    if (s->raw) SEEK64(s->rf, s->roff); else drmp3_seek_to_pcm_frame(&s->mp3, 0);
    s->pos = 0;
}

/* opens a track without touching the audio thread */
static int src_open(Src *s, int track, int loop) {
    memset(s, 0, sizeof *s);
    s->track = -1;
    if (disc) {
        const char *path;
        uint64_t off, stored, total;
        if (disc_audio(disc, track, &path, &off, &stored, &total) != 0) return -1;
        FILE *f = fopen(path, "rb");
        if (!f) return -1;
        setvbuf(f, NULL, _IOFBF, 64 * 1024);
        s->raw = 1; s->rf = f; s->roff = off; s->rstored = stored; s->total = total;
    } else {
        char path[1100];
        snprintf(path, sizeof path, "%s/Track%02d.mp3", music_dir, track);
        if (!drmp3_init_file(&s->mp3, path, NULL)) return -1;
        s->total = drmp3_get_pcm_frame_count(&s->mp3);
    }
    s->track = track; s->loop = loop; s->cut = loop;
    s->loop_end = s->total > LOOP_TRIM_FRAMES * 2 ? s->total - LOOP_TRIM_FRAMES : s->total;
    src_rewind(s);
    s->playing = 1;
    return 0;
}

/* reads up to `want` frames as stereo; returns frames, 0 at the end */
static int src_read(Src *s, int16_t *buf, int want) {
    uint64_t end = s->cut ? s->loop_end : s->total;
    if (s->pos >= end) return 0;
    if ((uint64_t)want > end - s->pos) want = (int)(end - s->pos);
    int got;
    if (s->raw) {
        if (s->pos < s->rstored) {
            uint64_t n = s->rstored - s->pos;
            if (n < (uint64_t)want) want = (int)n;
            got = (int)fread(buf, 4, want, s->rf);
            if (got <= 0) { memset(buf, 0, (size_t)want * 4); got = want; }
        } else {                        /* pregap not stored in the image */
            memset(buf, 0, (size_t)want * 4); got = want;
        }
    } else {
        static int16_t tmp[4096 * 2];
        int ch = s->mp3.channels;
        if (want > 4096 / (ch > 2 ? ch : 2) * 2) want = 4096 / (ch > 2 ? ch : 2) * 2;
        got = (int)drmp3_read_pcm_frames_s16(&s->mp3, want, tmp);
        if (got <= 0) { s->pos = end; return 0; }
        for (int i = 0; i < got; i++) {
            buf[i * 2]     = tmp[i * ch];
            buf[i * 2 + 1] = ch >= 2 ? tmp[i * ch + 1] : tmp[i * ch];
        }
    }
    s->pos += got;
    return got;
}

static void mix(void *ud, Uint8 *stream, int bytes) {
    (void)ud;
    int16_t *out = (int16_t *)stream;
    int frames = bytes / 4;
    memset(stream, 0, bytes);
    static int16_t buf[4096 * 2];

    /* music */
    int done = 0;
    if (!mu.playing && nx_ready && nx_delay > 0) { nx_delay -= frames; done = frames; }
    while (done < frames) {
        if (!mu.playing) {
            if (nx_ready && !fade_total && nx_delay <= 0) { src_close(&mu); mu = nx; nx.track = -1; nx_ready = 0; continue; }
            break;
        }
        int want = frames - done;
        if (want > 4096) want = 4096;
        int got = src_read(&mu, buf, want);
        if (got == 0) {
            if (mu.loop && !fade_total) { src_rewind(&mu); continue; }
            mu.playing = 0;
            if (fade_total) { fade_total = fade_left = 0; }
            continue;
        }
        for (int i = 0; i < got; i++) {
            int vol = 256;
            if (fade_total) {
                vol = fade_left * 256 / fade_total;
                if (fade_left > 0) fade_left--;
            }
            out[(done + i) * 2]     = (int16_t)(buf[i * 2] * vol / 256);
            out[(done + i) * 2 + 1] = (int16_t)(buf[i * 2 + 1] * vol / 256);
        }
        done += got;
        if (fade_total && fade_left <= 0) { mu.playing = 0; fade_total = 0; }
    }
    if (!mu.playing && nx_ready && !fade_total && nx_delay <= 0) { src_close(&mu); mu = nx; nx.track = -1; nx_ready = 0; }

    /* sound effect: 22050 -> 44100, linear interpolation */
    if (se.playing && se.pcm && se.len) {
        for (int i = 0; i < frames && se.playing; i++) {
            size_t k = (size_t)se.pos;
            double f = se.pos - k;
            int a = se.pcm[k], b = k + 1 < se.len ? se.pcm[k + 1] : a;
            int v = (int)(a + (b - a) * f);
            int vol = 256;
            if (se.fadein_total && se.fadein_done < se.fadein_total) vol = se.fadein_done++ * 256 / se.fadein_total;
            if (se.fade_total) { vol = vol * se.fade_left / se.fade_total; if (se.fade_left > 0) se.fade_left--; else { se.playing = 0; break; } }
            v = v * vol / 256;
            for (int c = 0; c < 2; c++) {
                int m = out[i * 2 + c] + v;
                out[i * 2 + c] = (int16_t)(m > 32767 ? 32767 : m < -32768 ? -32768 : m);
            }
            se.pos += 0.5;
            if (se.pos >= se.len) {
                se.pos = 0;
                if (se.loops_left > 0 && --se.loops_left == 0) se.playing = 0;
            }
        }
    }
}

void audio_use_disc(const Disc *d) { disc = d; }

int audio_init(const char *data_dir) {
    snprintf(music_dir, sizeof music_dir, "%s/music", data_dir);
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return -1;
    SDL_AudioSpec want = {0}, have;
    want.freq = RATE; want.format = AUDIO_S16SYS; want.channels = 2; want.samples = 1024; want.callback = mix;
    dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
    if (!dev) return -1;
    SDL_PauseAudioDevice(dev, 0);
    return 0;
}

void audio_quit(void) {
    if (dev) SDL_CloseAudioDevice(dev);
    dev = 0;
    src_close(&mu); src_close(&nx); nx_ready = 0;
    free(se.pcm);
}

int audio_music_play(int track, int loop) {
    if (!dev) return -1;
    Src s;
    if (src_open(&s, track, loop) != 0) return -1;
    SDL_LockAudioDevice(dev);
    src_close(&mu); src_close(&nx); nx_ready = 0;
    fade_total = fade_left = 0;
    mu = s;
    SDL_UnlockAudioDevice(dev);
    return 0;
}

int audio_music_fade_then_play(int ms, int track, int loop) {
    if (!dev) return -1;
    Src s;
    int rc = src_open(&s, track, loop);
    SDL_LockAudioDevice(dev);
    src_close(&nx); nx_ready = 0;
    if (rc == 0) { nx = s; nx_ready = 1; }
    nx_delay = 0;
    if (mu.playing) {
        if (!fade_total) { fade_total = fade_left = ms * RATE / 1000; if (!fade_total) mu.playing = 0; }
    } else nx_delay = ms * RATE / 1000;
    SDL_UnlockAudioDevice(dev);
    return rc;
}

void audio_music_stop(void) {
    if (!dev) return;
    SDL_LockAudioDevice(dev); src_close(&mu); src_close(&nx); nx_ready = 0; fade_total = fade_left = 0; SDL_UnlockAudioDevice(dev);
}

void audio_music_fadeout(int ms) {
    if (!dev) return;
    SDL_LockAudioDevice(dev);
    src_close(&nx); nx_ready = 0;
    if (mu.playing && !fade_total) { fade_total = fade_left = ms * RATE / 1000; if (!fade_total) mu.playing = 0; }
    SDL_UnlockAudioDevice(dev);
}

void audio_music_set_loop(int loop) {
    if (!dev) return;
    SDL_LockAudioDevice(dev);
    if (mu.track >= 0) mu.loop = loop && mu.cut;
    if (loop && mu.track >= 0 && !mu.playing && mu.cut && !nx_ready) { src_rewind(&mu); mu.playing = 1; }
    SDL_UnlockAudioDevice(dev);
}

int audio_music_track(void) { return mu.playing ? mu.track : -1; }

int audio_music_remaining_ms(void) {
    if (!mu.playing) return 0;
    if (mu.loop) return -1;
    uint64_t end = mu.cut ? mu.loop_end : mu.total;
    return mu.pos >= end ? 0 : (int)((end - mu.pos) * 1000 / RATE);
}

void audio_se_load(const int16_t *pcm, size_t n) {
    if (!dev) return;
    int16_t *copy = malloc(n * 2 + 2);
    if (!copy) return;
    memcpy(copy, pcm, n * 2);
    SDL_LockAudioDevice(dev);
    free(se.pcm);
    memset(&se, 0, sizeof se);
    se.pcm = copy; se.len = n;
    SDL_UnlockAudioDevice(dev);
}

void audio_se_unload(void) {
    if (!dev) return;
    SDL_LockAudioDevice(dev); free(se.pcm); memset(&se, 0, sizeof se); SDL_UnlockAudioDevice(dev);
}

void audio_se_play(int loops, int fadein_ms) {
    if (!dev) return;
    SDL_LockAudioDevice(dev);
    if (se.pcm) {
        se.playing = 1; se.pos = 0; se.loops_left = loops > 0 ? loops : -1;
        se.fadein_total = fadein_ms * RATE / 1000; se.fadein_done = 0;
        se.fade_total = se.fade_left = 0;
    }
    SDL_UnlockAudioDevice(dev);
}

void audio_se_fadeout(int ms) {
    if (!dev) return;
    SDL_LockAudioDevice(dev);
    if (se.playing) { se.fade_total = se.fade_left = ms * RATE / 1000; if (!se.fade_total) se.playing = 0; }
    SDL_UnlockAudioDevice(dev);
}

int audio_se_remaining_ms(void) {
    if (!se.playing || se.loops_left < 0) return -1;
    double left = (se.len - se.pos) + (double)(se.loops_left - 1) * se.len;
    return (int)(left * 1000 / 22050);
}
