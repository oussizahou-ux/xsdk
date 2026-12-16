/* hls_playlist: reads an HLS playlist text (.m3u8). A master playlist gives its variants (bandwidth, codecs, link);
 * a media playlist gives its segments (duration, link) and whether it has ended. Works on text only: no network. */
#ifndef HLS_PLAYLIST_H
#define HLS_PLAYLIST_H

#include <stdbool.h>
#include <stddef.h>

#define HLS_URI 512
#define HLS_CODECS 96
#define HLS_MAX 128

typedef struct {
    long bandwidth;                 /* bits per second, 0 if not given */
    int width, height;              /* from RESOLUTION=WxH, 0 if not given */
    char codecs[HLS_CODECS];        /* e.g. avc1.42e01e,mp4a.40.2 */
    char uri[HLS_URI];
} HlsVariant;

typedef struct {
    double duration;                /* seconds */
    char uri[HLS_URI];
} HlsSegment;

typedef struct {
    bool is_master;                 /* true when the text lists variants */
    bool ended;                     /* #EXT-X-ENDLIST seen (a finished, on-demand stream) */
    int variant_count, segment_count;
    HlsVariant variants[HLS_MAX];
    HlsSegment segments[HLS_MAX];
} HlsPlaylist;

/* Returns false if the text does not start with #EXTM3U. */
bool hls_parse(const char *text, HlsPlaylist *out);

#endif
