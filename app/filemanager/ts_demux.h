/* ts_demux: reads an MPEG transport stream (the .ts packets of HLS) and gives the video and audio data inside.
 * It finds the program table (PAT and PMT), then passes the payload of each PES packet to the sink:
 * kind TS_VIDEO for H.264 (Annex B), TS_AUDIO for AAC (ADTS) or MP3. No allocation, no libraries. */
#ifndef TS_DEMUX_H
#define TS_DEMUX_H

#include <stddef.h>
#include <stdint.h>

typedef enum { TS_VIDEO = 0, TS_AUDIO = 1 } TsKind;
typedef int (*TsSinkFn)(void *ctx, TsKind kind, const uint8_t *data, size_t len);

/* The same, with the timestamp (90 kHz, PTS) of each video or audio packet that starts a PES packet; -1 otherwise. */
typedef int (*TsTimedSinkFn)(void *ctx, TsKind kind, const uint8_t *data, size_t len, int64_t pts);
size_t ts_demux_timed(const uint8_t *data, size_t len, TsTimedSinkFn sink, void *ctx);

/* Returns the number of packets read (0 if the data is not a transport stream). Stops early if the sink returns non-zero. */
size_t ts_demux(const uint8_t *data, size_t len, TsSinkFn sink, void *ctx);

#endif
