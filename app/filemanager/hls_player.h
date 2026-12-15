/* hls_player: plays an HLS stream (http:// or https://) as a sequence of segments.
 * It keeps one H.264 decoder for the whole run, so segments flow in order without gaps.
 * Options: quality (a variant, or automatic by the measured speed), a first segment (for seeking),
 * a pre-buffer (segments fetched before the first picture), and a status callback with the speed. */
#ifndef HLS_PLAYER_H
#define HLS_PLAYER_H
#include <stdint.h>

typedef int (*PlayerFrameFn)(void *ctx, const uint16_t *rgb565, int width, int height);
typedef int (*PlayerStatusFn)(void *ctx, long bytes_per_sec, int buffering, int segment, int segments);

typedef struct {
    int variant;            /* -1 automatic, otherwise the index in the master list */
    int start_segment;      /* where to begin (0 = the start) */
    int prebuffer;          /* segments fetched before the first picture (at least 1) */
    int max_segments;       /* stop after this many (0 = all) */
    PlayerStatusFn status;  /* may be NULL */
    void *status_ctx;
} PlayerOpts;

typedef struct {
    long bandwidth;         /* bits per second, from the master list */
    char uri[512];
} PlayerVariant;

/* Seconds from the start of the playlist to the start of segment `index`. */
double player_time_of(const char *url, int index);
/* The segment that holds `seconds` (for seeking by 10 seconds). Returns 0 when the playlist cannot be read. */
int player_segment_at(const char *url, double seconds);
/* Returns the number of pictures, or a negative error (see video_play.h for the codes; -6 seek past the end). */
int player_play(const char *url, const PlayerOpts *o, PlayerFrameFn fn, void *ctx);

#endif
