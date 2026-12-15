#include "yuv2rgb.h"

static uint8_t clamp8(int v) { return v < 0 ? 0 : v > 255 ? 255 : (uint8_t)v; }

void yuv420_to_rgb565(const uint8_t *y, int ystride, const uint8_t *u, const uint8_t *v, int cstride,
                      int width, int height, uint16_t *out)
{
    for (int row = 0; row < height; row++) {
        const uint8_t *yp = y + (long)row * ystride;
        const uint8_t *up = u + (long)(row / 2) * cstride;
        const uint8_t *vp = v + (long)(row / 2) * cstride;
        uint16_t *op = out + (long)row * width;
        for (int col = 0; col < width; col++) {
            const int c = yp[col] - 16;
            const int d = up[col / 2] - 128;
            const int e = vp[col / 2] - 128;
            const uint8_t r = clamp8((298 * c + 409 * e + 128) >> 8);
            const uint8_t g = clamp8((298 * c - 100 * d - 208 * e + 128) >> 8);
            const uint8_t b = clamp8((298 * c + 516 * d + 128) >> 8);
            op[col] = (uint16_t)(((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3));
        }
    }
}
