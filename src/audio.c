/* Audio: CD music (mp3 files) and the sound-effect buffer, mixed with SDL audio.
 *
 * Looping CD tracks: LVNS3.EXE (0x40137F) ends a looping track 2 s 37 frames
 * (187 CD frames) before the length MCI reports and starts it again. The rips
 * for _inmm are padded with about 2.5 s of silence for exactly this, so the
 * same cut is applied here. Played straight from a CD image, the track runs
 * from INDEX 01 to the next track's INDEX 01 (what MCI reports), so the cut
 * lands in the next track's pregap just as it did on the real drive.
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

static struct {
    int track, loop, playing;
    drmp3 mp3;
    int raw;                            /* streaming CD-DA from the image */
    FILE *rf;
    uint64_t rstored;                   /* frames actually in the file */
    uint64_t roff;
    uint64_t total, pos, loop_end;
    int fade_total, fade_left;          /* in frames; 0 = no fade */
} mu = { .track = -1 };

static struct {
    int16_t *pcm;                       /* 22050 Hz mono */
    size_t len;
    int playing, loops_left;            /* -1 endless */
    double pos;                         /* in source samples */
    int fadein_total, fadein_done;      /* frames at 44100 */
    int fade_total, fade_left;
} se;

static void mix(void *ud, Uint8 *stream, int bytes) {
    (void)ud;
    int16_t *out = (int16_t *)stream;
    int frames = bytes / 4;
    memset(stream, 0, bytes);
    static int16_t buf[4096 * 2];

    /* music */
    int done = 0;
    while (mu.playing && done < frames) {
        int want = frames - done;
        if (want > 4096) want = 4096;
        uint64_t end = mu.loop ? mu.loop_end : mu.total;
        if (mu.pos >= end) {
            if (mu.loop) {
                if (mu.raw) SEEK64(mu.rf, mu.roff); else drmp3_seek_to_pcm_frame(&mu.mp3, 0);
                mu.pos = 0; continue;
            }
            mu.playing = 0; break;
        }
        if ((uint64_t)want > end - mu.pos) want = (int)(end - mu.pos);
        drmp3_uint64 got;
        int ch;
        if (mu.raw) {
            ch = 2;
            if (mu.pos < mu.rstored) {
                uint64_t n = mu.rstored - mu.pos;
                if (n < (uint64_t)want) want = (int)n;
                got = fread(buf, 4, want, mu.rf);
                if (got == 0) { memset(buf, 0, (size_t)want * 4); got = want; }
            } else {                    /* pregap not stored in the image */
                memset(buf, 0, (size_t)want * 4); got = want;
            }
        } else {
            ch = mu.mp3.channels;
            got = drmp3_read_pcm_frames_s16(&mu.mp3, want, buf);
        }
        if (got == 0) { mu.pos = end; continue; }
        for (drmp3_uint64 i = 0; i < got; i++) {
            int vol = 256;
            if (mu.fade_total) {
                vol = mu.fade_left * 256 / mu.fade_total;
                if (mu.fade_left > 0) mu.fade_left--;
            }
            int l, r;
            if (ch >= 2) { l = buf[i * ch]; r = buf[i * ch + 1]; }
            else l = r = buf[i];
            out[(done + i) * 2]     = (int16_t)(l * vol / 256);
            out[(done + i) * 2 + 1] = (int16_t)(r * vol / 256);
        }
        done += (int)got; mu.pos += got;
        if (mu.fade_total && mu.fade_left <= 0) { mu.playing = 0; break; }
    }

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
    if (mu.track >= 0) { if (mu.raw) fclose(mu.rf); else drmp3_uninit(&mu.mp3); }
    mu.track = -1;
    free(se.pcm);
}

static void music_close(void) {
    if (mu.track >= 0) { if (mu.raw) fclose(mu.rf); else drmp3_uninit(&mu.mp3); }
    mu.track = -1; mu.playing = 0;
}

int audio_music_play(int track, int loop) {
    if (!dev) return -1;
    if (disc) {
        const char *path;
        uint64_t off, stored, total;
        if (disc_audio(disc, track, &path, &off, &stored, &total) != 0) return -1;
        FILE *f = fopen(path, "rb");
        if (!f) return -1;
        setvbuf(f, NULL, _IOFBF, 64 * 1024);
        SEEK64(f, off);
        SDL_LockAudioDevice(dev);
        music_close();
        mu.raw = 1; mu.rf = f; mu.roff = off; mu.rstored = stored;
        mu.track = track; mu.loop = loop; mu.pos = 0; mu.fade_total = mu.fade_left = 0;
        mu.total = total;
        mu.loop_end = mu.total > LOOP_TRIM_FRAMES * 2 ? mu.total - LOOP_TRIM_FRAMES : mu.total;
        mu.playing = 1;
        SDL_UnlockAudioDevice(dev);
        return 0;
    }
    char path[1100];
    snprintf(path, sizeof path, "%s/Track%02d.mp3", music_dir, track);
    SDL_LockAudioDevice(dev);
    music_close();
    int ok = drmp3_init_file(&mu.mp3, path, NULL);
    if (ok) {
        mu.raw = 0;
        mu.track = track; mu.loop = loop; mu.pos = 0; mu.fade_total = mu.fade_left = 0;
        mu.total = drmp3_get_pcm_frame_count(&mu.mp3);
        drmp3_seek_to_pcm_frame(&mu.mp3, 0);
        mu.loop_end = mu.total > LOOP_TRIM_FRAMES * 2 ? mu.total - LOOP_TRIM_FRAMES : mu.total;
        mu.playing = 1;
    }
    SDL_UnlockAudioDevice(dev);
    return ok ? 0 : -1;
}

void audio_music_stop(void) {
    if (!dev) return;
    SDL_LockAudioDevice(dev); music_close(); SDL_UnlockAudioDevice(dev);
}

void audio_music_fadeout(int ms) {
    if (!dev) return;
    SDL_LockAudioDevice(dev);
    if (mu.playing) { mu.fade_total = mu.fade_left = ms * RATE / 1000; if (!mu.fade_total) mu.playing = 0; }
    SDL_UnlockAudioDevice(dev);
}

int audio_music_track(void) { return mu.playing ? mu.track : -1; }

int audio_music_remaining_ms(void) {
    if (!mu.playing || mu.loop) return -1;
    return (int)((mu.total - mu.pos) * 1000 / RATE);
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
