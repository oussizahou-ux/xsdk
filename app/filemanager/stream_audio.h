/* stream_audio: a ring of sound for a playing stream. The decoder pushes 48 kHz stereo samples (one thread),
 * the audio thread mixes what is there into the output. When the ring is full the new samples are dropped
 * (the decoder never waits for the sound). */
#ifndef STREAM_AUDIO_H
#define STREAM_AUDIO_H
#include <stdint.h>

void stream_audio_reset(void);
/* frames: stereo frames (2 samples each), interleaved 16-bit */
void stream_audio_push(const int16_t *interleaved, uint32_t frames);
/* adds the stream's sound to left/right (n samples each), scaled by volume; silence where there is none */
void stream_audio_mix(float *left, float *right, uint32_t n, float volume);

#endif
