#ifndef TH_AUDIO_H
#define TH_AUDIO_H
#include <stdint.h>
#include <stddef.h>
#include "disc.h"

/* CD music from the disc image, or else <dir>/music/TrackNN.mp3 (the files
 * made for _inmm), and the
 * single sound-effect buffer (TH_VDxx.P16, 22050 Hz mono 16-bit). */
int  audio_init(const char *data_dir);
void audio_use_disc(const Disc *d);           /* play CD-DA from the image instead of mp3s */
void audio_quit(void);

int  audio_music_play(int track, int loop);   /* 0 = ok */
void audio_music_stop(void);
void audio_music_fadeout(int ms);             /* then stops */
int  audio_music_fade_then_play(int ms, int track, int loop); /* fade out (or wait, if silent), then play */
void audio_music_set_loop(int loop);          /* 0: finish at the loop point; 1: loop again (restarts if it ended) */
int  audio_music_track(void);                 /* -1 = none */
int  audio_music_remaining_ms(void);          /* until the end; -1 when looping, 0 when stopped */

void audio_se_load(const int16_t *pcm, size_t samples);   /* copies */
void audio_se_unload(void);
void audio_se_play(int loops, int fadein_ms);             /* loops 0 = endless */
void audio_se_fadeout(int ms);
int  audio_se_remaining_ms(void);             /* -1 when endless or stopped */

#endif
