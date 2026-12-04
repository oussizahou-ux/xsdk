/* player: plays WAV files (16-bit PCM, 48 kHz, mono or stereo). A reader thread fills a ring of samples from the file;
 * the audio thread takes what it needs with player_mix. Nothing here depends on the console. */
#ifndef PLAYER_H
#define PLAYER_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PLAYER_MAX_TRACKS 512
#define PLAYER_PATH 512

typedef struct {
    char title[256];
    char artist[256];
    uint32_t seconds;            /* whole length */
} PlayerInfo;

void player_init(void);
void player_shutdown(void);

/* The list to play, and where to start. paths are copied. */
bool player_set_list(const char (*paths)[PLAYER_PATH], int count, int start);
bool player_play(void);           /* opens the current track and starts the reader; false if it can't */
void player_toggle_pause(void);
void player_next(void);
void player_prev(void);
void player_stop(void);

bool player_active(void);         /* a track is open (playing or paused) */
bool player_paused(void);
int player_index(void);
int player_count(void);
uint32_t player_position_seconds(void);
PlayerInfo player_info(void);
const char *player_error(void);   /* why the last open failed, or "" */
bool player_track_ended(void);    /* the file is played out: the UI moves on */
void player_restart_list(void);   /* back to the first track, and play it */

/* Called by the audio thread: adds the music to left/right (n samples each), scaled by volume (0..1). */
void player_mix(float *left, float *right, uint32_t n, float volume);

#ifdef __cplusplus
}
#endif
#endif
