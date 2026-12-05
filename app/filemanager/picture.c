#include "picture.h"

#include <stddef.h>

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
