#include "lavc_dec.h"

#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>

struct LavDec {
    AVCodecContext *ctx;      /* created at the first segment, from its stream parameters */
    AVFrame *frame;
    AVPacket *pkt;
    AVRational tb;            /* time base of the current segment */
    int64_t t0;               /* the first picture timestamp (in tb units) */
    int have_t0;
    int64_t fallback;        /* picture count, for streams without timestamps */
};

LavDec *lavc_dec_open(void)
{
    LavDec *d = calloc(1, sizeof *d);
    if (!d) return NULL;
    d->frame = av_frame_alloc();
    d->pkt = av_packet_alloc();
    if (!d->frame || !d->pkt) { av_frame_free(&d->frame); av_packet_free(&d->pkt); free(d); return NULL; }
    return d;
}

void lavc_dec_close(LavDec *d)
{
    if (!d) return;
    avcodec_free_context(&d->ctx);
    av_frame_free(&d->frame);
    av_packet_free(&d->pkt);
    free(d);
}

/* the bytes of the segment, read from memory */
typedef struct { const uint8_t *p; size_t left; } Mem;

static int mem_read(void *opaque, uint8_t *buf, int size)
{
    Mem *m = opaque;
    if (m->left == 0) return AVERROR_EOF;
    const int n = (int)(m->left < (size_t)size ? m->left : (size_t)size);
    memcpy(buf, m->p, (size_t)n);
    m->p += n;
    m->left -= (size_t)n;
    return n;
}

/* hands one decoded picture to the caller; returns non-zero to stop */
static int emit(LavDec *d, LavFrameFn fn, void *ctx, int *count)
{
    AVFrame *f = d->frame;
    if (f->format != AV_PIX_FMT_YUV420P) return -4;
    double secs;
    /* the packet timestamp (pts) is the reliable one for TS; best_effort is not used */
    const int64_t ts = f->pts;
    if (ts != AV_NOPTS_VALUE) {
        if (!d->have_t0) { d->t0 = ts; d->have_t0 = 1; }
        secs = (double)(ts - d->t0) * av_q2d(d->tb);
    } else {
        secs = (double)d->fallback / 25.0;
    }
    d->fallback++;
    const int r = fn(ctx, f->width, f->height, f->data[0], f->linesize[0], f->data[1], f->data[2], f->linesize[1], secs);
    (*count)++;
    return r != 0 ? 1 : 0;
}

/* sends decoded pictures out until the decoder needs more input */
static int drain(LavDec *d, LavFrameFn fn, void *ctx, int *count)
{
    for (;;) {
        const int rc = avcodec_receive_frame(d->ctx, d->frame);
        if (rc == AVERROR(EAGAIN) || rc == AVERROR_EOF) return 0;
        if (rc < 0) return -3;
        const int s = emit(d, fn, ctx, count);
        av_frame_unref(d->frame);
        if (s < 0) return -4;
        if (s > 0) return 1;
    }
}

int lavc_dec_segment(LavDec *d, const uint8_t *data, size_t len, LavFrameFn fn, void *ctx)
{
    if (!d || !data || len == 0) return -1;
    Mem mem = { data, len };
    const size_t bufsz = 32768;
    unsigned char *buf = av_malloc(bufsz);
    if (!buf) return -5;
    AVIOContext *pb = avio_alloc_context(buf, (int)bufsz, 0, &mem, mem_read, NULL, NULL);
    if (!pb) { av_free(buf); return -5; }
    AVFormatContext *fmt = avformat_alloc_context();
    if (!fmt) { avio_context_free(&pb); return -5; }
    fmt->pb = pb;
    fmt->flags |= AVFMT_FLAG_CUSTOM_IO;
    int rc = -1, count = 0, vidx = -1;
    const AVInputFormat *ts = av_find_input_format("mpegts");
    if (avformat_open_input(&fmt, NULL, ts, NULL) < 0) goto done_noclose;
    if (avformat_find_stream_info(fmt, NULL) < 0) { rc = -1; goto done; }
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            fmt->streams[i]->codecpar->codec_id == AV_CODEC_ID_H264) { vidx = (int)i; break; }
    }
    if (vidx < 0) { rc = -2; goto done; }
    d->tb = fmt->streams[vidx]->time_base;
    if (!d->ctx) {
        const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_H264);
        if (!codec) { rc = -3; goto done; }
        d->ctx = avcodec_alloc_context3(codec);
        if (!d->ctx) { rc = -5; goto done; }
        if (avcodec_parameters_to_context(d->ctx, fmt->streams[vidx]->codecpar) < 0) { rc = -3; goto done; }
        if (avcodec_open2(d->ctx, codec, NULL) < 0) { rc = -3; goto done; }
    }
    for (;;) {
        const int rr = av_read_frame(fmt, d->pkt);
        if (rr < 0) break;                       /* end of the segment */
        if (d->pkt->stream_index != vidx) { av_packet_unref(d->pkt); continue; }
        const int sr = avcodec_send_packet(d->ctx, d->pkt);
        av_packet_unref(d->pkt);
        if (sr < 0) { rc = -3; goto done; }
        const int dr = drain(d, fn, ctx, &count);
        if (dr < 0) { rc = dr == -4 ? -4 : -3; goto done; }
        if (dr > 0) break;                       /* the caller stopped */
    }
    /* flush what is left in the decoder at the end of this segment */
    avcodec_send_packet(d->ctx, NULL);
    const int fr = drain(d, fn, ctx, &count);
    /* reset the decoder for the next segment (each segment starts with a key picture) */
    avcodec_flush_buffers(d->ctx);
    rc = fr < 0 ? fr : count;
done:
    avformat_close_input(&fmt);
    avio_context_free(&pb);
    return rc;
done_noclose:
    avformat_free_context(fmt);
    avio_context_free(&pb);
    return rc;
}
