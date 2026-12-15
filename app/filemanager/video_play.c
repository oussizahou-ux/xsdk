#include "video_play.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "h264dec.h"
#include "hls_playlist.h"
#include "net_http.h"
#include "ts_demux.h"
#include "yuv2rgb.h"
#ifdef UPDATE_TLS
#include "update_tls.h"
#endif

/* one download: https:// through TLS (in the TLS build), http:// as it is */
static int fetch(const char *url, NetBodyFn sink, void *ctx)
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

/* the video part of the transport stream, collected for the whole run */
static int keep_video(void *ctx, TsKind kind, const uint8_t *d, size_t n)
{
    if (kind != TS_VIDEO) return 0;
    return mem_add(ctx, d, n);
}

typedef struct { VideoFrameFn fn; void *ctx; uint16_t *rgb; size_t rgb_cap; int shown; int stopped; } Play;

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
    p->shown++;
    if (p->fn(p->ctx, p->rgb, w, h) != 0) { p->stopped = 1; return 1; }
    return 0;
}

int video_play(const char *url, int max_segments, VideoFrameFn fn, void *ctx)
{
    char cur[512];
    snprintf(cur, sizeof cur, "%s", url);
    char *text = NULL;
    if (load_text(cur, &text) != 0) return -1;
    static HlsPlaylist pl;
    if (!hls_parse(text, &pl)) { free(text); return -2; }
    free(text);
    if (pl.is_master) {
        if (pl.variant_count == 0) return -2;
        char next[512];
        absolute(cur, pl.variants[0].uri, next, sizeof next);
        snprintf(cur, sizeof cur, "%s", next);
        text = NULL;
        if (load_text(cur, &text) != 0) return -1;
        if (!hls_parse(text, &pl) || pl.is_master) { free(text); return -2; }
        free(text);
    }
    Mem video = { 0, 0, 0, 0 };
    int n = pl.segment_count < max_segments ? pl.segment_count : max_segments;
    for (int i = 0; i < n; i++) {
        char seg[512];
        absolute(cur, pl.segments[i].uri, seg, sizeof seg);
        Mem s = { 0, 0, 0, 0 };
        if (fetch(seg, mem_add, &s) != 200 || s.failed) { free(s.data); free(video.data); return s.failed ? -4 : -3; }
        ts_demux(s.data, s.len, keep_video, &video);
        free(s.data);
        if (video.failed) { free(video.data); return -4; }
    }
    if (video.len == 0) { free(video.data); return -3; }
    H264Dec *dec = NULL;
    if (h264dec_open(&dec) != 0) { free(video.data); return -5; }
    Play p = { fn, ctx, NULL, 0, 0, 0 };
    const int rc = h264dec_feed(dec, video.data, video.len, on_picture, &p);
    h264dec_close(dec);
    free(video.data);
    free(p.rgb);
    if (p.stopped) return p.shown;
    if (rc < 0) return -5;
    return p.shown;
}
