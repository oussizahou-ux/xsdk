#include "lavc_dec.h"

#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/pixfmt.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libavutil/samplefmt.h>
#include <libswresample/swresample.h>

struct LavDec {
    AVCodecContext *ctx;      /* created at the first segment, from its stream parameters */
    AVFrame *frame;
    AVPacket *pkt;
    AVRational tb;            /* time base of the current segment */
    uint8_t *conv[3];         /* 8-bit planes made from a 10-bit picture */
    size_t convcap[3];
    int64_t t0;               /* the first picture timestamp (in tb units) */
    int have_t0;
    int64_t fallback;        /* picture count, for streams without timestamps */
    AVCodecContext *actx;    /* the audio decoder, from the first segment's audio stream */
    AVFrame *aframe;
    SwrContext *swr;
    int swr_rate;
    enum AVSampleFormat swr_fmt;
    int swr_ch;
    LavAudioFn afn;
    void *actx_user;
    int skip_nonref;          /* 1: the decoder skips pictures that are not used as references (faster) */
    int a_rate;               /* from the audio stream: used when a frame does not say */
    AVChannelLayout a_layout;
};

void lavc_dec_set_audio(LavDec *d, LavAudioFn fn, void *ctx)
{
    if (!d) return;
    d->afn = fn;
    d->actx_user = ctx;
}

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
    avcodec_free_context(&d->actx);
    av_channel_layout_uninit(&d->a_layout);
    for (int i = 0; i < 3; i++) free(d->conv[i]);
    av_frame_free(&d->frame);
    av_frame_free(&d->aframe);
    swr_free(&d->swr);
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
    const uint8_t *py[3] = { f->data[0], f->data[1], f->data[2] };
    int ls[3] = { f->linesize[0], f->linesize[1], f->linesize[2] };
    const int w = f->width, h = f->height, cw = (w + 1) / 2, ch = (h + 1) / 2;
    if (f->format == AV_PIX_FMT_YUV420P || f->format == AV_PIX_FMT_YUVJ420P) {
        /* the same layout (YUVJ only differs in its full value range) */
    } else if (f->format == AV_PIX_FMT_YUV420P10LE) {
        /* 10-bit: each sample is two bytes, little-endian; keep the top 8 bits */
        const int pw[3] = { w, cw, cw }, ph[3] = { h, ch, ch };
        for (int p = 0; p < 3; p++) {
            const size_t need = (size_t)pw[p] * ph[p];
            if (need > d->convcap[p]) {
                uint8_t *n = realloc(d->conv[p], need);
                if (!n) return -4;
                d->conv[p] = n;
                d->convcap[p] = need;
            }
            for (int r = 0; r < ph[p]; r++) {
                const uint8_t *src = f->data[p] + (size_t)r * f->linesize[p];
                uint8_t *dst = d->conv[p] + (size_t)r * pw[p];
                for (int k = 0; k < pw[p]; k++) {
                    const unsigned v = (unsigned)src[2 * k] | ((unsigned)src[2 * k + 1] << 8);
                    dst[k] = (uint8_t)(v >> 2);
                }
            }
            py[p] = d->conv[p];
            ls[p] = pw[p];
        }
    } else {
        return -4;
    }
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
    const int r = fn(ctx, w, h, py[0], ls[0], py[1], py[2], ls[1], secs);
    (*count)++;
    return r != 0 ? 1 : 0;
}

/* turns the decoded audio of one frame into 48 kHz stereo 16-bit and hands it out */
static void out_audio(LavDec *d, AVFrame *f)
{
    if (!d->afn || f->nb_samples <= 0) return;
    if (!d->swr || d->swr_rate != f->sample_rate || d->swr_fmt != f->format || d->swr_ch != f->ch_layout.nb_channels) {
        swr_free(&d->swr);
        AVChannelLayout out_l;
        av_channel_layout_default(&out_l, 2);
        if (swr_alloc_set_opts2(&d->swr, &out_l, AV_SAMPLE_FMT_S16, 48000, &f->ch_layout, f->format, f->sample_rate, 0, NULL) < 0) { d->swr = NULL; return; }
        if (swr_init(d->swr) < 0) { swr_free(&d->swr); return; }
        d->swr_rate = f->sample_rate;
        d->swr_fmt = f->format;
        d->swr_ch = f->ch_layout.nb_channels;
    }
    const int max = (int)av_rescale_rnd(swr_get_delay(d->swr, f->sample_rate) + f->nb_samples, 48000, f->sample_rate, AV_ROUND_UP);
    uint8_t *out = NULL;
    if (av_samples_alloc(&out, NULL, 2, max, AV_SAMPLE_FMT_S16, 0) < 0) return;
    const int n = swr_convert(d->swr, &out, max, (const uint8_t **)f->extended_data, f->nb_samples);
    if (n > 0) d->afn(d->actx_user, (const int16_t *)out, n);
    av_freep(&out);
}

/* sends the decoded audio frames out until the audio decoder needs more input */
static void drain_audio(LavDec *d)
{
    if (!d->actx || !d->aframe) return;
    for (;;) {
        const int rc = avcodec_receive_frame(d->actx, d->aframe);
        if (rc < 0) return;
        /* the frame's own values first; then the decoder's; then the stream's; then the usual stereo 48 kHz */
        if (d->aframe->sample_rate <= 0) d->aframe->sample_rate = d->actx->sample_rate > 0 ? d->actx->sample_rate
                                                              : (d->a_rate > 0 ? d->a_rate : 48000);
        if (d->aframe->ch_layout.nb_channels <= 0) {
            if (d->actx->ch_layout.nb_channels > 0) av_channel_layout_copy(&d->aframe->ch_layout, &d->actx->ch_layout);
            else if (d->a_layout.nb_channels > 0) av_channel_layout_copy(&d->aframe->ch_layout, &d->a_layout);
            else av_channel_layout_default(&d->aframe->ch_layout, 2);
        }
        out_audio(d, d->aframe);
        av_frame_unref(d->aframe);
    }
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
    int rc = -1, count = 0, vidx = -1, aidx = -1;
    /* the format is found from the data itself (MPEG-TS, fragmented MP4, ...) */
    if (avformat_open_input(&fmt, NULL, NULL, NULL) < 0) { rc = -1; goto done_noclose; }
    if (avformat_find_stream_info(fmt, NULL) < 0) { rc = -1; goto done; }
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_VIDEO &&
            (fmt->streams[i]->codecpar->codec_id == AV_CODEC_ID_H264 ||
             fmt->streams[i]->codecpar->codec_id == AV_CODEC_ID_HEVC)) { vidx = (int)i; break; }
    }
    if (vidx < 0) { rc = -2; goto done; }
    d->tb = fmt->streams[vidx]->time_base;
    for (unsigned i = 0; i < fmt->nb_streams; i++) {
        if (fmt->streams[i]->codecpar->codec_type == AVMEDIA_TYPE_AUDIO) { aidx = (int)i; break; }
    }
    if (!d->ctx) {
        const AVCodec *codec = avcodec_find_decoder(fmt->streams[vidx]->codecpar->codec_id);
        if (!codec) { rc = -3; goto done; }
        d->ctx = avcodec_alloc_context3(codec);
        if (!d->ctx) { rc = -5; goto done; }
        /* less work per picture, so the decoder keeps up with the stream: skip the smoothing filter on pictures
         * that are not used as references, and use the fast decoding paths (a small loss of sharpness) */
        d->ctx->thread_count = 1;
        d->ctx->skip_loop_filter = AVDISCARD_NONREF;
        d->ctx->flags2 |= AV_CODEC_FLAG2_FAST;
        d->ctx->skip_frame = d->skip_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
        if (avcodec_parameters_to_context(d->ctx, fmt->streams[vidx]->codecpar) < 0) { rc = -3; goto done; }
        if (avcodec_open2(d->ctx, codec, NULL) < 0) { rc = -3; goto done; }
    }
    if (aidx >= 0 && !d->actx && d->afn) {
        const AVCodec *ac = avcodec_find_decoder(fmt->streams[aidx]->codecpar->codec_id);
        if (ac) {
            d->actx = avcodec_alloc_context3(ac);
            if (d->actx && avcodec_parameters_to_context(d->actx, fmt->streams[aidx]->codecpar) >= 0 && avcodec_open2(d->actx, ac, NULL) >= 0) {
                d->aframe = av_frame_alloc();
                d->a_rate = fmt->streams[aidx]->codecpar->sample_rate;
                av_channel_layout_uninit(&d->a_layout);
                av_channel_layout_copy(&d->a_layout, &fmt->streams[aidx]->codecpar->ch_layout);
            } else {
                avcodec_free_context(&d->actx);
            }
        }
    }
    for (;;) {
        const int rr = av_read_frame(fmt, d->pkt);
        if (rr < 0) break;                       /* end of the segment */
        if (d->pkt->stream_index == aidx && d->actx) {
            avcodec_send_packet(d->actx, d->pkt);
            av_packet_unref(d->pkt);
            drain_audio(d);
            continue;
        }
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
    if (d->actx) {
        avcodec_send_packet(d->actx, NULL);
        drain_audio(d);
        avcodec_flush_buffers(d->actx);
    }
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

void lavc_dec_set_skip_nonref(LavDec *d, int on)
{
    if (!d) return;
    d->skip_nonref = on ? 1 : 0;
    if (d->ctx) d->ctx->skip_frame = d->skip_nonref ? AVDISCARD_NONREF : AVDISCARD_DEFAULT;
}
