/* video_play: plays the first segments of an HLS stream (http:// links): the playlist, the segments, the
 * video part of each segment (MPEG-TS), decoded with H.264 and handed out as RGB565 pictures. */
#ifndef VIDEO_PLAY_H
#define VIDEO_PLAY_H
#include <stdint.h>

/* seconds: the time of this picture from the start of the video, from the stream's own timestamps */
typedef int (*VideoFrameFn)(void *ctx, const uint16_t *rgb565, int width, int height, double seconds);

/* Returns the number of pictures shown, or a negative error: -1 the playlist, -2 not HLS, -3 a segment,
 * -4 out of memory, -5 the decoder. A non-zero return from fn stops playback early (not an error). */
int video_play(const char *url, int max_segments, VideoFrameFn fn, void *ctx);
/* Plays from a chosen segment, in a chosen quality (variant -1 = the first one). Same results as video_play. */
int video_play_range(const char *url, int variant, int start_segment, int max_segments, VideoFrameFn fn, void *ctx);
/* Number of qualities in a master list (0 for a plain list, -1 if the playlist cannot be read). */
int video_variant_count(const char *url, int variant_hint);
/* The segment that holds `seconds` in the chosen quality (0 when unknown). */
int video_segment_at(const char *url, int variant, double seconds);
/* Seconds from the start of the list to the start of segment `index`. */
double video_time_of(const char *url, int variant, int index);
/* The speed of the last downloads, in bytes per second. */
extern long video_speed_bps;

/* 1 once after the decoder stays behind the stream (read clears it) */
int video_decode_too_slow(void);

/* 1 while a live stream plays (its list has no end tag) */
int video_is_live(void);

/* The quality at `index` of a master list: its bandwidth and size. Returns 0 when there is no such quality. */
int video_variant_info(const char *url, int index, long *bps, int *width, int *height);

#include "prefetch.h"
/* The thread functions the app gives for the download-ahead (NULL = download in the same thread). */
void video_set_prefetch_host(const PrefetchHost *h);
/* a folder where about a minute of segments is kept on disk ahead of the decoder (NULL = in memory) */
void video_set_buffer_dir(const char *dir);

#endif
