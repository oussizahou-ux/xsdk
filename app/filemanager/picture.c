#include "picture.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

void picture_to_rgb565(const uint8_t *src, uint32_t sw, uint32_t sh, uint16_t *dst, uint32_t dw, uint32_t dh)
{
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t y0 = (uint32_t)((uint64_t)y * sh / dh);
        uint32_t y1 = (uint32_t)((uint64_t)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t x0 = (uint32_t)((uint64_t)x * sw / dw);
            uint32_t x1 = (uint32_t)((uint64_t)(x + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t r = 0, g = 0, b = 0, n = 0;
            for (uint32_t yy = y0; yy < y1 && yy < sh; yy++) {
                for (uint32_t xx = x0; xx < x1 && xx < sw; xx++) {
                    const uint8_t *p = src + ((size_t)yy * sw + xx) * 4;
                    uint32_t a = p[3];
                    r += (uint32_t)p[0] * a / 255;
                    g += (uint32_t)p[1] * a / 255;
                    b += (uint32_t)p[2] * a / 255;
                    n++;
                }
            }
            uint32_t R = n ? (uint32_t)(r / n) : 0, G = n ? (uint32_t)(g / n) : 0, B = n ? (uint32_t)(b / n) : 0;
            dst[(size_t)y * dw + x] = (uint16_t)(((R >> 3) << 11) | ((G >> 2) << 5) | (B >> 3));
        }
    }
}

void picture_to_rgba(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dw, uint32_t dh)
{
    for (uint32_t y = 0; y < dh; y++) {
        uint32_t y0 = (uint32_t)((uint64_t)y * sh / dh), y1 = (uint32_t)((uint64_t)(y + 1) * sh / dh);
        if (y1 <= y0) y1 = y0 + 1;
        for (uint32_t x = 0; x < dw; x++) {
            uint32_t x0 = (uint32_t)((uint64_t)x * sw / dw), x1 = (uint32_t)((uint64_t)(x + 1) * sw / dw);
            if (x1 <= x0) x1 = x0 + 1;
            uint64_t r = 0, g = 0, b = 0, a = 0, n = 0;
            for (uint32_t yy = y0; yy < y1 && yy < sh; yy++)
                for (uint32_t xx = x0; xx < x1 && xx < sw; xx++) {
                    const uint8_t *p = src + ((size_t)yy * sw + xx) * 4;
                    r += p[0] * (uint32_t)p[3]; g += p[1] * (uint32_t)p[3]; b += p[2] * (uint32_t)p[3];
                    a += p[3]; n++;
                }
            uint8_t *d = dst + ((size_t)y * dw + x) * 4;
            if (a) { d[0] = (uint8_t)(r / a); d[1] = (uint8_t)(g / a); d[2] = (uint8_t)(b / a); }
            else { d[0] = d[1] = d[2] = 0; }
            d[3] = (uint8_t)(n ? a / n : 0);
        }
    }
}

static int close_to(const uint8_t *p, const uint8_t *c, int tol)
{
    for (int k = 0; k < 3; k++) {
        int d = (int)p[k] - (int)c[k];
        if (d < 0) d = -d;
        if (d > tol) return 0;
    }
    return 1;
}

uint32_t picture_cut_background(uint8_t *rgba, uint32_t w, uint32_t h, int tol)
{
    if (!w || !h) return 0;
    const uint8_t key[3] = { rgba[0], rgba[1], rgba[2] };    /* the top-left corner is the background */
    const size_t total = (size_t)w * h;
    uint8_t *queued = (uint8_t *)calloc(total, 1);           /* each pixel is pushed at most once */
    uint32_t *queue = (uint32_t *)malloc(total * sizeof *queue);
    if (!queued || !queue) { free(queued); free(queue); return 0; }
    uint32_t head = 0, tail = 0, cleared = 0;
#define PUSH(i) do { uint32_t _i = (i); if (!queued[_i]) { queued[_i] = 1; queue[tail++] = _i; } } while (0)
    for (uint32_t x = 0; x < w; x++) { PUSH(x); PUSH(x + (h - 1) * w); }
    for (uint32_t y = 0; y < h; y++) { PUSH(y * w); PUSH((w - 1) + y * w); }
    while (head < tail) {
        const uint32_t idx = queue[head++];
        uint8_t *p = rgba + (size_t)idx * 4;
        if (!close_to(p, key, tol)) continue;      /* not background: the cut stops here */
        p[3] = 0;
        cleared++;
        const uint32_t x = idx % w, y = idx / w;
        if (x > 0) PUSH(idx - 1);
        if (x + 1 < w) PUSH(idx + 1);
        if (y > 0) PUSH(idx - w);
        if (y + 1 < h) PUSH(idx + w);
    }
#undef PUSH
    free(queued);
    free(queue);
    return cleared;
}
