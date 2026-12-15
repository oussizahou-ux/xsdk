/* h264dec: H.264 decoding through OpenH264 (BSD). Feed it the Annex B stream (start codes) of one or more NAL units;
 * every decoded picture comes back through the callback as three planes (Y, U, V) with their line sizes. */
#ifndef H264DEC_H
#define H264DEC_H

#include <stddef.h>
#include <stdint.h>

typedef struct H264Dec H264Dec;

typedef int (*H264FrameFn)(void *ctx, int width, int height,
                           const uint8_t *y, int ystride,
                           const uint8_t *u, const uint8_t *v, int cstride);

/* Creates the decoder for Baseline/Main/High streams as OpenH264 allows. Returns 0 on success. */
int h264dec_open(H264Dec **out);
void h264dec_close(H264Dec *d);
/* Decodes a whole Annex B buffer: splits it into NAL units and calls fn for each picture that comes out.
 * Returns the number of pictures, or a negative error. */
int h264dec_feed(H264Dec *d, const uint8_t *data, size_t len, H264FrameFn fn, void *ctx);

#endif
