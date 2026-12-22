/* lavc_dec: decodes the video of MPEG-TS segments with FFmpeg (H.264 High too). One decoder is kept for the whole
 * stream, so the segments flow in order. Pictures come out as YUV 4:2:0 planes. */
#ifndef LAVC_DEC_H
#define LAVC_DEC_H
#include <stddef.h>
#include <stdint.h>

typedef struct LavDec LavDec;
/* seconds: the time of the picture from the first picture decoded by this decoder (from the stream timestamps) */
typedef int (*LavFrameFn)(void *ctx, int width, int height,
                          const uint8_t *y, int ystride, const uint8_t *u, const uint8_t *v, int cstride, double seconds);

LavDec *lavc_dec_open(void);
void lavc_dec_close(LavDec *d);
/* Decodes one MPEG-TS segment. Returns the number of pictures, or a negative error:
 * -1 the segment is not a transport stream, -2 no H.264 video, -3 the decoder, -4 a picture is not 4:2:0,
 * -5 out of memory. A non-zero return from fn stops the segment (not an error). */
int lavc_dec_segment(LavDec *d, const uint8_t *data, size_t len, LavFrameFn fn, void *ctx);

/* Sound: the 48 kHz stereo 16-bit samples of the segment's audio, as they are decoded (n stereo frames). */
typedef void (*LavAudioFn)(void *ctx, const int16_t *interleaved, int frames);
/* 1 = skip the pictures that are not used as references (the decoder works faster, the picture moves less smoothly) */
void lavc_dec_set_skip_nonref(LavDec *d, int on);
/* Sets where the sound goes (NULL = none). Keep it set for the whole stream. */
void lavc_dec_set_audio(LavDec *d, LavAudioFn fn, void *ctx);

#endif
