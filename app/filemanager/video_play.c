#include "video_play.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "h264dec.h"
#include "hls_playlist.h"
#include "net_http.h"
#include "ts_demux.h"
#include "yuv2rgb.h"
#ifdef UPDATE_TLS
#include "update_tls.h"
#endif
#ifdef FFMPEG_ENABLED
#include "lavc_dec.h"
#include "stream_audio.h"
#include "prefetch.h"
#endif

/* the host's thread functions for the prefetch (set once by the app; NULL = download in the same thread) */
static const PrefetchHost *g_pf_host = NULL;
void video_set_prefetch_host(const PrefetchHost *h) { g_pf_host = h; }

/* the folder where the segments are kept ahead (NULL = in memory, about ten seconds) */
static const char *g_disk_dir = NULL;
void video_set_buffer_dir(const char *dir) { g_disk_dir = dir; }
#include <time.h>

static int g_live = 0;
static int g_too_slow = 0;   /* set when decoding stays behind the stream (the app then lowers the quality) */
int video_decode_too_slow(void)
{
    const int r = g_too_slow;
    g_too_slow = 0;
    return r;
}
static double mono_secs(void)
{
    struct timespec t;
    clock_gettime(CLOCK_REALTIME, &t);
    return (double)t.tv_sec + (double)t.tv_nsec / 1e9;
}
int video_is_live(void) { return g_live; }

typedef struct { uint8_t *data; size_t len, cap; int failed; } Mem;

static int mem_add(void *ctx, const uint8_t *d, size_t n)
{
    Mem *m = ctx;
    if (m->len + n > m->cap) {
        size_t cap = m->cap ? m->cap : 256 * 1024;
        while (cap < m->len + n) cap *= 2;
        uint8_t *p = realloc(m->data, cap);
        if (!p) { m->failed = 1; return 1; }
        m->data = p;
        m->cap = cap;
    }
    memcpy(m->data + m->len, d, n);
    m->len += n;
    return 0;
}

long video_speed_bps = 0;
static long s_bytes = 0;
static double s_secs = 0.0;

/* the bytes that pass through, for the speed */
static int count_sink(void *ctx, const uint8_t *d, size_t n)
{
    struct { NetBodyFn fn; void *ctx; } *c = ctx;
    s_bytes += (long)n;
    return c->fn(c->ctx, d, n);
}

static int fetch_raw(const char *url, NetBodyFn sink, void *ctx)
{
    if (strncmp(url, "https://", 8) == 0) {
#ifdef UPDATE_TLS
        return update_https_get(url, sink, ctx);
#else
        return -8;                               /* this build has no TLS */
#endif
    }
    return net_http_get(url, sink, ctx);
}

/* one download: https:// through TLS in the TLS build, http:// as it is; measures the speed */
static int fetch(const char *url, NetBodyFn sink, void *ctx)
{
    struct { NetBodyFn fn; void *ctx; } c = { sink, ctx };
    struct timespec t0, t1;
    clock_gettime(CLOCK_REALTIME, &t0);
    const int rc = fetch_raw(url, count_sink, &c);
    clock_gettime(CLOCK_REALTIME, &t1);
    s_secs += (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
    if (s_secs > 0.0) video_speed_bps = (long)(s_bytes / s_secs);
    return rc;
}

static void absolute(const char *base, const char *uri, char *out, size_t cap)
{
    if (strncmp(uri, "http://", 7) == 0 || strncmp(uri, "https://", 8) == 0) { snprintf(out, cap, "%s", uri); return; }
    if (uri[0] == '/') {
        const char *host = strstr(base, "://");
        const char *end = host ? strchr(host + 3, '/') : NULL;
        size_t n = end ? (size_t)(end - base) : strlen(base);
        snprintf(out, cap, "%.*s%s", (int)n, base, uri);
        return;
    }
    const char *slash = strrchr(base, '/');
    size_t n = slash ? (size_t)(slash - base + 1) : strlen(base);
    snprintf(out, cap, "%.*s%s", (int)n, base, uri);
}

static int load_text(const char *url, char **out)
{
    Mem m = { 0, 0, 0, 0 };
    if (fetch(url, mem_add, &m) != 200 || m.failed) { free(m.data); return -1; }
    char *t = realloc(m.data, m.len + 1);
    if (!t) { free(m.data); return -4; }
    t[m.len] = 0;
    *out = t;
    return 0;
}

/* The media list to play: a master list gives its qualities; `variant` picks one (-1 = the first).
 * Returns 0 and fills media_url and pl; a negative error otherwise. */
static int open_media(const char *url, int variant, char media_url[512], HlsPlaylist *pl, int *qualities)
{
    char cur[512];
    snprintf(cur, sizeof cur, "%s", url);
    char *text = NULL;
    if (load_text(cur, &text) != 0) return -1;
    if (!hls_parse(text, pl)) { free(text); return -2; }
    free(text);
    if (qualities) *qualities = pl->is_master ? pl->variant_count : 0;
    if (pl->is_master) {
        if (pl->variant_count == 0) return -2;
        /* automatic: the lightest quality, so the download keeps up; a chosen quality is used as it is */
        int pick = 0;
        if (variant >= 0 && variant < pl->variant_count) {
            pick = variant;
        } else {
            for (int k = 1; k < pl->variant_count; k++) {
                if (pl->variants[k].bandwidth > 0 && pl->variants[k].bandwidth < pl->variants[pick].bandwidth) pick = k;
            }
        }
        char next[512];
        absolute(cur, pl->variants[pick].uri, next, sizeof next);
        snprintf(cur, sizeof cur, "%s", next);
        text = NULL;
        if (load_text(cur, &text) != 0) return -1;
        if (!hls_parse(text, pl) || pl->is_master) { free(text); return -2; }
        free(text);
    }
    snprintf(media_url, 512, "%s", cur);
    return 0;
}

int video_variant_count(const char *url, int variant_hint)
{
    HlsPlaylist pl;
    char media[512];
    int q = 0;
    if (open_media(url, variant_hint, media, &pl, &q) != 0) return -1;
    return q;
}

int video_segment_at(const char *url, int variant, double seconds)
{
    HlsPlaylist pl;
    char media[512];
    if (open_media(url, variant, media, &pl, NULL) != 0) return 0;
    double t = 0.0;
    for (int i = 0; i < pl.segment_count; i++) {
        if (t + pl.segments[i].duration > seconds) return i;
        t += pl.segments[i].duration;
    }
    return pl.segment_count > 0 ? pl.segment_count - 1 : 0;
}

double video_time_of(const char *url, int variant, int index)
{
    HlsPlaylist pl;
    char media[512];
    if (open_media(url, variant, media, &pl, NULL) != 0) return 0.0;
    double t = 0.0;
    for (int i = 0; i < index && i < pl.segment_count; i++) t += pl.segments[i].duration;
    return t;
}

#define PTS_MAX 4096
typedef struct { Mem data; int64_t pts[PTS_MAX]; int npts; } Video;

/* the video part of the transport stream, and the timestamp of each picture (PES packet) */
static int keep_video(void *ctx, TsKind kind, const uint8_t *d, size_t n, int64_t pts)
{
    Video *v = ctx;
    if (kind != TS_VIDEO) return 0;
    if (pts >= 0 && v->npts < PTS_MAX) v->pts[v->npts++] = pts;
    return mem_add(&v->data, d, n);
}

/* frames per second from the gaps between timestamps (the middle gap, so a late packet does not count) */
static double frame_rate(const Video *v)
{
    if (v->npts < 3) return 25.0;
    static int64_t gaps[PTS_MAX];
    int g = 0;
    for (int i = 1; i < v->npts; i++) {
        const int64_t d = v->pts[i] - v->pts[i - 1];
        if (d > 0) gaps[g++] = d;
    }
    if (g == 0) return 25.0;
    for (int i = 1; i < g; i++) {
        const int64_t x = gaps[i];
        int j = i - 1;
        while (j >= 0 && gaps[j] > x) { gaps[j + 1] = gaps[j]; j--; }
        gaps[j + 1] = x;
    }
    return 90000.0 / (double)gaps[g / 2];
}

typedef struct { VideoFrameFn fn; void *ctx; uint16_t *rgb; size_t rgb_cap; int shown; int stopped; double fps; } Play;

static int on_picture(void *ctx, int w, int h, const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int cs)
{
    Play *p = ctx;
    const size_t need = (size_t)w * h;
    if (need > p->rgb_cap) {
        uint16_t *r = realloc(p->rgb, need * 2);
        if (!r) return 1;
        p->rgb = r;
        p->rgb_cap = need;
    }
    yuv420_to_rgb565(y, ys, u, v, cs, w, h, p->rgb);
    const double seconds = p->shown / p->fps;
    p->shown++;
    if (p->fn(p->ctx, p->rgb, w, h, seconds) != 0) { p->stopped = 1; return 1; }
    return 0;
}

#ifdef FFMPEG_ENABLED
/* FFmpeg path: each segment is decoded as it arrives (its MPEG-TS and H.264 High are handled by FFmpeg) */
typedef struct { VideoFrameFn fn; void *ctx; uint16_t *rgb; size_t rgb_cap; int shown; int stopped; } LavPlay;

static int lav_picture(void *c, int w, int h, const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int cs, double secs)
{
    LavPlay *p = c;
    const size_t need = (size_t)w * h;
    if (need > p->rgb_cap) {
        uint16_t *r = realloc(p->rgb, need * 2);
        if (!r) return 1;
        p->rgb = r;
        p->rgb_cap = need;
    }
    yuv420_to_rgb565(y, ys, u, v, cs, w, h, p->rgb);
    p->shown++;
    if (p->fn(p->ctx, p->rgb, w, h, secs) != 0) { p->stopped = 1; return 1; }
    return 0;
}

static void sound_out(void *ctx, const int16_t *s, int n) { (void)ctx; stream_audio_push(s, (uint32_t)n); }

/* the code of an FFmpeg-side failure, as the screen shows it:
 * -7 the container is not known, -9 no H.264/HEVC video in it, -5 the decoder failed,
 * -10 the picture format is not 4:2:0, -4 out of memory */
static int lav_error(int r)
{
    switch (r) {
    case -1: return -7;
    case -2: return -9;
    case -3: return -5;
    case -4: return -10;
    default: return -4;
    }
}

/* the code of a download failure: -11 this build cannot use https, -12 the server answered with an error
 * (the link expired or the file is gone), -13 the connection failed, -14 a live stream stopped giving segments */
static int fetch_error(int rc, int failed)
{
    if (failed) return -4;
    if (rc == -8) return -11;
    if (rc > 0) return -12;
    return -13;
}

static int pf_fetch(const char *url, uint8_t **data, size_t *len)
{
    Mem m = { 0, 0, 0, 0 };
    const int rc = fetch(url, mem_add, &m);
    if (rc != 200 || m.failed) { free(m.data); return m.failed ? -4 : rc; }
    *data = m.data;
    *len = m.len;
    return 200;
}

static int play_ffmpeg(const char *media, const HlsPlaylist *pl, int start, int end, VideoFrameFn fn, void *ctx)
{
    LavDec *dec = lavc_dec_open();
    if (!dec) return -5;
    lavc_dec_set_audio(dec, sound_out, NULL);
    stream_audio_reset();
    LavPlay p = { fn, ctx, NULL, 0, 0, 0 };
    int err = 0;
    const int n = end - start;
    char (*urls)[512] = n > 0 ? malloc((size_t)n * sizeof *urls) : NULL;
    const char **ptrs = n > 0 ? malloc((size_t)n * sizeof *ptrs) : NULL;
    if (!urls || !ptrs) { free(urls); free(ptrs); lavc_dec_close(dec); return -4; }
    /* about ten seconds are downloaded ahead of the decoder */
    double secs = 0.0;
    int ahead = 1;
    for (int k = 0; k < n; k++) {
        absolute(media, pl->segments[start + k].uri, urls[k], sizeof urls[k]);
        ptrs[k] = urls[k];
        if (secs < (g_disk_dir ? 60.0 : 10.0)) { ahead = k + 1; secs += pl->segments[start + k].duration; }
    }
    if (ahead < 2) ahead = 2;
    if (!g_disk_dir && ahead > 16) ahead = 16;
    Prefetch *pf = g_disk_dir ? prefetch_open_disk(ptrs, n, ahead, g_pf_host, pf_fetch, g_disk_dir)
                              : prefetch_open(ptrs, n, ahead, g_pf_host, pf_fetch);
    if (!pf) { free(urls); free(ptrs); lavc_dec_close(dec); return -4; }
    int i_seg = 0, slow_strikes = 0, skipping = 0;
    for (;;) {
        uint8_t *d = NULL;
        size_t len = 0;
        const int r = prefetch_next(pf, &d, &len);
        if (r == 0) break;                          /* all the segments are played */
        if (r == -20) break;                        /* stopped by the user while it waited */
        if (r != 1) { err = fetch_error(r, 0); break; }
        /* how long this segment took to decode, against how long it lasts */
        const double t0 = mono_secs();
        const int dr = lavc_dec_segment(dec, d, len, lav_picture, &p);
        const double took = mono_secs() - t0;
        free(d);
        if (p.stopped) break;
        if (dr < 0) { err = lav_error(dr); break; }
        const double dur = (i_seg < end - start) ? pl->segments[start + i_seg].duration : 2.0;
        i_seg++;
        if (took > dur) {
            if (++slow_strikes >= 2 && !skipping) { skipping = 1; lavc_dec_set_skip_nonref(dec, 1); }
            if (slow_strikes >= 4) { g_too_slow = 1; break; }
        } else {
            slow_strikes = 0;
        }
    }
    prefetch_close(pf);
    free(urls);
    free(ptrs);
    lavc_dec_close(dec);
    free(p.rgb);
    if (err < 0 && !p.stopped) return err;
    return p.shown;
}
#endif

#ifdef FFMPEG_ENABLED
/* a live stream: the list is read again every second; new segments are decoded as they come; it ends when the
 * list gets its end tag, when the caller stops, or after a minute without any new segment */
static int play_live_ffmpeg(const char *url, int variant, VideoFrameFn fn, void *ctx)
{
    LavDec *dec = lavc_dec_open();
    if (!dec) return -5;
    lavc_dec_set_audio(dec, sound_out, NULL);
    stream_audio_reset();
    LavPlay p = { fn, ctx, NULL, 0, 0, 0 };
    char last[512];
    last[0] = 0;
    int idle = 0, err = 0;
    g_live = 1;
    for (;;) {
        HlsPlaylist pl;
        char media[512];
        if (open_media(url, variant, media, &pl, NULL) != 0) {
            idle++;
        } else {
            int from = -1;
            if (last[0]) {
                for (int i = 0; i < pl.segment_count; i++) {
                    char seg[512];
                    absolute(media, pl.segments[i].uri, seg, sizeof seg);
                    if (strcmp(seg, last) == 0) { from = i + 1; break; }
                }
            }
            if (from < 0) from = pl.segment_count > 3 ? pl.segment_count - 3 : 0;   /* a new viewer starts near the live edge */
            int progressed = 0;
            for (int i = from; i < pl.segment_count && !p.stopped; i++) {
                char seg[512];
                absolute(media, pl.segments[i].uri, seg, sizeof seg);
                Mem s = { 0, 0, 0, 0 };
                const int frc = fetch(seg, mem_add, &s);
        if (frc != 200 || s.failed) { free(s.data); err = fetch_error(frc, s.failed); break; }
                const int r = lavc_dec_segment(dec, s.data, s.len, lav_picture, &p);
                free(s.data);
                if (r < 0 && !p.stopped) { err = lav_error(r); break; }
                snprintf(last, sizeof last, "%s", seg);
                progressed = 1;
            }
            if (err < 0 || p.stopped) break;
            if (pl.ended) break;                  /* the broadcast is over */
            idle = progressed ? 0 : idle + 1;
        }
        if (idle > 60) { err = -14; break; }       /* a minute without any new segment */
        if (p.stopped) break;
        struct timespec t = { 1, 0 };
        nanosleep(&t, NULL);
    }
    g_live = 0;
    lavc_dec_close(dec);
    free(p.rgb);
    if (err < 0 && !p.stopped) return err;
    return p.shown;
}
#endif

int video_play_range(const char *url, int variant, int start, int max_segments, VideoFrameFn fn, void *ctx)
{
    HlsPlaylist pl;
    char media[512];
    if (open_media(url, variant, media, &pl, NULL) != 0) return -1;
#ifdef FFMPEG_ENABLED
    if (!pl.ended) return play_live_ffmpeg(url, variant, fn, ctx);
#endif
    const int total = pl.segment_count;
    if (start < 0) start = 0;
    if (start >= total) return -6;
    int end = total;
    if (max_segments > 0 && start + max_segments < end) end = start + max_segments;
#ifdef FFMPEG_ENABLED
    return play_ffmpeg(media, &pl, start, end, fn, ctx);
#endif
    static Video video;
    memset(&video, 0, sizeof video);
    for (int i = start; i < end; i++) {
        char seg[512];
        absolute(media, pl.segments[i].uri, seg, sizeof seg);
        Mem s = { 0, 0, 0, 0 };
        const int frc = fetch(seg, mem_add, &s);
        if (frc != 200 || s.failed) { free(s.data); free(video.data.data); return fetch_error(frc, s.failed); }
        ts_demux_timed(s.data, s.len, keep_video, &video);
        free(s.data);
        if (video.data.failed) { free(video.data.data); return -4; }
    }
    if (video.data.len == 0) { free(video.data.data); return -3; }
    H264Dec *dec = NULL;
    if (h264dec_open(&dec) != 0) { free(video.data.data); return -5; }
    Play p = { fn, ctx, NULL, 0, 0, 0, frame_rate(&video) };
    const int rc = h264dec_feed(dec, video.data.data, video.data.len, on_picture, &p);
    h264dec_close(dec);
    free(video.data.data);
    free(p.rgb);
    if (p.stopped) return p.shown;
    if (rc < 0) return -5;
    return p.shown;
}

int video_variant_info(const char *url, int index, long *bps, int *width, int *height)
{
    char *text = NULL;
    if (load_text(url, &text) != 0) return 0;
    static HlsPlaylist pl;
    const int ok = hls_parse(text, &pl) && pl.is_master && index >= 0 && index < pl.variant_count;
    if (ok) {
        *bps = pl.variants[index].bandwidth;
        *width = pl.variants[index].width;
        *height = pl.variants[index].height;
    }
    free(text);
    return ok;
}

int video_play(const char *url, int max_segments, VideoFrameFn fn, void *ctx)
{
    return video_play_range(url, -1, 0, max_segments, fn, ctx);
}
