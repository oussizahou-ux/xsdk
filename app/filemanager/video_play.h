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
#endif
