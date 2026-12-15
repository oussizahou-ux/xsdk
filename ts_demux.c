#include "ts_demux.h"
#include <stdint.h>

#define TS_PACKET 188
#define MAX_PIDS 32

typedef struct {
    int pmt_pid;                 /* 0 until the program table says where the PMT is */
    int video_pid, audio_pid;    /* -1 until found */
    int pid_kind[8192];          /* per PID: -1 none, else TsKind */
} TsState;

static int pid_of(const uint8_t *p) { return ((p[1] & 0x1F) << 8) | p[2]; }

/* the payload of a packet, after the adaptation field (if any); returns its length, 0 if none */
static size_t payload_of(const uint8_t *p, const uint8_t **out)
{
    int afc = (p[3] >> 4) & 0x3;
    size_t off = 4;
    if (afc == 0 || afc == 2) return 0;
    if (afc == 3) {
        const size_t al = p[4];
        off += 1 + al;
        if (off > TS_PACKET) return 0;
    }
    *out = p + off;
    return TS_PACKET - off;
}

/* the PAT: the first program's PMT PID */
static void read_pat(TsState *s, const uint8_t *sec, size_t n)
{
    if (n < 12) return;
    size_t sl = ((sec[1] & 0x0F) << 8) | sec[2];
    size_t end = 3 + sl - 4;                        /* the CRC is the last 4 bytes */
    for (size_t i = 8; i + 4 <= end && i + 4 <= n; i += 4) {
        const int prog = (sec[i] << 8) | sec[i + 1];
        const int pid = ((sec[i + 2] & 0x1F) << 8) | sec[i + 3];
        if (prog != 0) { s->pmt_pid = pid; return; }
    }
}

/* the PMT: which PID carries the video (0x1B H.264) and which carries the audio (0x0F AAC, 0x03/0x04 MP3) */
static void read_pmt(TsState *s, const uint8_t *sec, size_t n)
{
    if (n < 12) return;
    size_t sl = ((sec[1] & 0x0F) << 8) | sec[2];
    size_t end = 3 + sl - 4;
    size_t pil = ((sec[10] & 0x0F) << 8) | sec[11];
    size_t i = 12 + pil;
    while (i + 5 <= end && i + 5 <= n) {
        const int type = sec[i];
        const int pid = ((sec[i + 1] & 0x1F) << 8) | sec[i + 2];
        const size_t il = ((sec[i + 3] & 0x0F) << 8) | sec[i + 4];
        if (type == 0x1B && s->video_pid < 0) { s->video_pid = pid; s->pid_kind[pid] = TS_VIDEO; }
        if ((type == 0x0F || type == 0x03 || type == 0x04) && s->audio_pid < 0) { s->audio_pid = pid; s->pid_kind[pid] = TS_AUDIO; }
        i += 5 + il;
    }
}

/* the PTS of a PES packet that starts at p (its header is at p+6), or -1 when it has none */
static int64_t pes_pts(const uint8_t *p, size_t n)
{
    if (n < 14) return -1;
    if (!(p[7] & 0x80)) return -1;                  /* no PTS flag */
    return (((int64_t)(p[9] >> 1) & 0x07) << 30) | ((int64_t)p[10] << 22) | (((int64_t)p[11] >> 1) << 15)
         | ((int64_t)p[12] << 7) | ((int64_t)p[13] >> 1);
}

struct OldSink { TsSinkFn fn; void *ctx; };
static int old_adapter(void *ctx, TsKind kind, const uint8_t *data, size_t len, int64_t pts)
{
    (void)pts;
    struct OldSink *o = ctx;
    return o->fn(o->ctx, kind, data, len);
}

size_t ts_demux(const uint8_t *data, size_t len, TsSinkFn sink, void *ctx)
{
    struct OldSink o = { sink, ctx };
    return ts_demux_timed(data, len, old_adapter, &o);
}

size_t ts_demux_timed(const uint8_t *data, size_t len, TsTimedSinkFn sink, void *ctx)
{
    static TsState s;
    for (int i = 0; i < 8192; i++) s.pid_kind[i] = -1;
    s.pmt_pid = 0;
    s.video_pid = -1;
    s.audio_pid = -1;
    size_t packets = 0;
    /* the packets start with the sync byte 0x47; find the first one */
    size_t start = 0;
    while (start < len && data[start] != 0x47) start++;
    /* pass 1: the program tables are in the first packets, usually before the media */
    for (size_t off = start; off + TS_PACKET <= len; off += TS_PACKET) {
        const uint8_t *p = data + off;
        if (p[0] != 0x47) continue;
        const int pid = pid_of(p);
        const int pusi = (p[1] & 0x40) != 0;
        const uint8_t *pay;
        const size_t pl = payload_of(p, &pay);
        if (pl == 0) continue;
        if (pid == 0 && pusi) { read_pat(&s, pay + 1 + pay[0], pl - 1 - pay[0]); continue; }
        if (s.pmt_pid && pid == s.pmt_pid && pusi) { read_pmt(&s, pay + 1 + pay[0], pl - 1 - pay[0]); }
        if (s.video_pid >= 0 && s.audio_pid >= 0) break;
    }
    if (s.video_pid < 0 && s.audio_pid < 0) return 0;
    /* pass 2: the payloads of the media PIDs, in order */
    for (size_t off = start; off + TS_PACKET <= len; off += TS_PACKET) {
        const uint8_t *p = data + off;
        if (p[0] != 0x47) continue;
        packets++;
        const int pid = pid_of(p);
        if (pid >= 8192 || s.pid_kind[pid] < 0) continue;
        const uint8_t *pay;
        size_t pl = payload_of(p, &pay);
        if (pl == 0) continue;
        int64_t pts = -1;
        if (p[1] & 0x40) {                          /* a new PES packet: read its timestamp, skip its header */
            if (pl < 9 || pay[0] != 0 || pay[1] != 0 || pay[2] != 1) continue;
            pts = pes_pts(pay, pl);
            const size_t hdr = 9 + pay[8];
            if (hdr >= pl) continue;
            pay += hdr;
            pl -= hdr;
        }
        if (sink(ctx, (TsKind)s.pid_kind[pid], pay, pl, pts) != 0) break;
    }
    return packets;
}
