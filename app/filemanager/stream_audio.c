#include "stream_audio.h"

#define CAP (48000u * 3u)                 /* three seconds of stereo frames */

static float g_buf[CAP * 2];
static volatile uint32_t g_r, g_w;        /* counters, not positions: they only grow (wrap-around is harmless) */

void stream_audio_reset(void)
{
    __atomic_store_n(&g_w, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&g_r, 0, __ATOMIC_RELEASE);
}

void stream_audio_push(const int16_t *s, uint32_t frames)
{
    uint32_t w = __atomic_load_n(&g_w, __ATOMIC_RELAXED);
    const uint32_t r = __atomic_load_n(&g_r, __ATOMIC_ACQUIRE);
    for (uint32_t i = 0; i < frames; i++) {
        if (w - r >= CAP) break;                       /* full: the rest is dropped */
        const uint32_t p = (w % CAP) * 2;
        g_buf[p] = s[2 * i] / 32768.0f;
        g_buf[p + 1] = s[2 * i + 1] / 32768.0f;
        w++;
    }
    __atomic_store_n(&g_w, w, __ATOMIC_RELEASE);
}

void stream_audio_mix(float *left, float *right, uint32_t n, float volume)
{
    const uint32_t r = __atomic_load_n(&g_r, __ATOMIC_RELAXED);
    const uint32_t w = __atomic_load_n(&g_w, __ATOMIC_ACQUIRE);
    uint32_t avail = w - r;
    uint32_t k = 0;
    for (; k < n && k < avail; k++) {
        const uint32_t p = ((r + k) % CAP) * 2;
        left[k] += g_buf[p] * volume;
        right[k] += g_buf[p + 1] * volume;
    }
    __atomic_store_n(&g_r, r + k, __ATOMIC_RELEASE);
}
