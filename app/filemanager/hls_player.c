#include "hls_player.h"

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
#include "video_play.h"

typedef struct { uint8_t *data; size_t len, cap; int failed; } Buf;

static int buf_add(void *ctx, const uint8_t *d, size_t n)
{
    Buf *b = ctx;
    if (b->len + n > b->cap) {
        size_t cap = b->cap ? b->cap : 256 * 1024;
        while (cap < b->len + n) cap *= 2;
        uint8_t *p = realloc(b->data, cap);
        if (!p) { b->failed = 1; return 1; }
        b->data = p;
        b->cap = cap;
    }
    memcpy(b->data + b->len, d, n);
    b->len += n;
    return 0;
}

static void buf_free(Buf *b) { free(b->data); b->data = NULL; b->len = b->cap = 0; }

/* one download: https:// through TLS in the TLS build, http:// as it is */
static int fetch(const char *url, Buf *b)
{
    if (strncmp(url, "https://", 8) == 0) {
#ifdef UPDATE_TLS
        return update_https_get(url, buf_add, b);
#else
        return -8;
#endif
    }
    return net_http_get(url, buf_add, b);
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

/* the playlist the stream plays: a master list gives its variants, a media list gives the segments */
typedef struct {
    char url[512];             /* the media playlist's own address */
    HlsPlaylist pl;
    int master_count;
    PlayerVariant variants[HLS_MAX];
} Playlist;

static int read_playlist(const char *url, HlsPlaylist *p)
{
    Buf b = { 0, 0, 0, 0 };
    if (fetch(url, &b) != 200 || b.failed) { buf_free(&b); return -1; }
    char *t = realloc(b.data, b.len + 1);
    if (!t) { buf_free(&b); return -4; }
    t[b.len] = 0;
    const int ok = hls_parse(t, p);
    free(t);
    return ok ? 0 : -2;
}

static int load(const char *url, int variant, Playlist *out)
{
    memset(out, 0, sizeof *out);
    snprintf(out->url, sizeof out->url, "%s", url);
    static HlsPlaylist p;
    int rc = read_playlist(url, &p);
    if (rc) return rc;
    if (p.is_master) {
        if (p.variant_count == 0) return -2;
        out->master_count = p.variant_count;
        for (int i = 0; i < p.variant_count && i < HLS_MAX; i++) {
            out->variants[i].bandwidth = p.variants[i].bandwidth;
            absolute(url, p.variants[i].uri, out->variants[i].uri, sizeof out->variants[i].uri);
        }
        int pick = variant >= 0 && variant < p.variant_count ? variant : 0;
        snprintf(out->url, sizeof out->url, "%s", out->variants[pick].uri);
        rc = read_playlist(out->url, &p);
        if (rc) return rc;
        if (p.is_master) return -2;
    }
    out->pl = p;
    return 0;
}

double player_time_of(const char *url, int index)
{
    Playlist pl;
    if (load(url, -1, &pl) != 0) return -1.0;
    double t = 0.0;
    for (int i = 0; i < index && i < pl.pl.segment_count; i++) t += pl.pl.segments[i].duration;
    return t;
}

int player_segment_at(const char *url, double seconds)
{
    Playlist pl;
    if (load(url, -1, &pl) != 0) return 0;
    double t = 0.0;
    for (int i = 0; i < pl.pl.segment_count; i++) {
        if (t + pl.pl.segments[i].duration > seconds) return i;
        t += pl.pl.segments[i].duration;
    }
    return pl.pl.segment_count > 0 ? pl.pl.segment_count - 1 : 0;
}

/* the video part of one segment */
static int keep_video(void *ctx, TsKind kind, const uint8_t *d, size_t n)
{
    if (kind != TS_VIDEO) return 0;
    return buf_add(ctx, d, n);
}

typedef struct {
    PlayerFrameFn fn;
    void *ctx;
    uint16_t *rgb;
    size_t rgb_cap;
    int shown;
    int stopped;
} Show;

static int on_picture(void *ctx, int w, int h, const uint8_t *y, int ys, const uint8_t *u, const uint8_t *v, int cs)
{
    Show *s = ctx;
    const size_t need = (size_t)w * h;
    if (need > s->rgb_cap) {
        uint16_t *r = realloc(s->rgb, need * 2);
        if (!r) return 1;
        s->rgb = r;
        s->rgb_cap = need;
    }
    yuv420_to_rgb565(y, ys, u, v, cs, w, h, s->rgb);
    s->shown++;
    if (s->fn(s->ctx, s->rgb, w, h) != 0) { s->stopped = 1; return 1; }
    return 0;
}

#define QUEUE_MAX 8

int player_play(const char *url, const PlayerOpts *o, PlayerFrameFn fn, void *ctx)
{
    Playlist pl;
    int rc = load(url, o->variant, &pl);
    if (rc) return rc == -2 ? -2 : -1;
    const int total = pl.pl.segment_count;
    int start = o->start_segment < 0 ? 0 : o->start_segment;
    if (start >= total) return -6;
    int end = total;
    if (o->max_segments > 0 && start + o->max_segments < end) end = start + o->max_segments;
    int pre = o->prebuffer < 1 ? 1 : o->prebuffer;
    if (pre > QUEUE_MAX) pre = QUEUE_MAX;

    /* the queue of downloaded segments, in order */
    Buf queue[QUEUE_MAX];
    memset(queue, 0, sizeof queue);
    int q_head = 0, q_count = 0, next_fetch = start;
    long total_bytes = 0;
    double total_secs = 0.0;
    H264Dec *dec = NULL;
    if (h264dec_open(&dec) != 0) return -5;
    Show show = { fn, ctx, NULL, 0, 0, 0 };
    int played = 0;
    int result = 0;

    while (played < end - start) {
        /* keep the buffer full; while it is below the pre-buffer, the screen says so */
        while (q_count < pre && next_fetch < end) {
            char seg[512];
            absolute(pl.url, pl.pl.segments[next_fetch].uri, seg, sizeof seg);
            Buf b = { 0, 0, 0, 0 };
            struct timespec t0, t1;
            clock_gettime(CLOCK_REALTIME, &t0);
            const int frc = fetch(seg, &b);
            clock_gettime(CLOCK_REALTIME, &t1);
            if (frc != 200 || b.failed) { buf_free(&b); result = b.failed ? -4 : -3; goto done; }
            total_bytes += (long)b.len;
            total_secs += (double)(t1.tv_sec - t0.tv_sec) + (double)(t1.tv_nsec - t0.tv_nsec) / 1e9;
            queue[(q_head + q_count) % QUEUE_MAX] = b;
            q_count++;
            next_fetch++;
            if (o->status) {
                const long bps = total_secs > 0.0 ? (long)(total_bytes / total_secs) : 0;
                if (o->status(o->status_ctx, bps, q_count < pre, next_fetch - 1, total) != 0) { result = -7; goto done; }
            }
        }
        if (q_count == 0) break;
        /* the oldest segment: its video goes to the one decoder */
        Buf seg = queue[q_head];
        queue[q_head] = (Buf){ 0, 0, 0, 0 };
        q_head = (q_head + 1) % QUEUE_MAX;
        q_count--;
        Buf vid = { 0, 0, 0, 0 };
        ts_demux(seg.data, seg.len, keep_video, &vid);
        buf_free(&seg);
        if (vid.failed) { buf_free(&vid); result = -4; goto done; }
        if (vid.len > 0) {
            const int prc = h264dec_feed(dec, vid.data, vid.len, on_picture, &show);
            buf_free(&vid);
            if (show.stopped) break;
            if (prc < 0) { result = -5; goto done; }
        } else {
            buf_free(&vid);
        }
        played++;
        if (o->status) {
            const long bps = total_secs > 0.0 ? (long)(total_bytes / total_secs) : 0;
            if (o->status(o->status_ctx, bps, 0, start + played - 1, total) != 0) break;
        }
    }
done:
    for (int i = 0; i < QUEUE_MAX; i++) buf_free(&queue[i]);
    h264dec_close(dec);
    free(show.rgb);
    if (result < 0) return result;
    return show.shown;
}
