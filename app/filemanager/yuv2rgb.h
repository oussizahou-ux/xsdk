/* yuv2rgb: converts one 4:2:0 picture (Y, U, V planes) to 16-bit RGB565 for the screen. BT.601, limited range. */
#ifndef YUV2RGB_H
#define YUV2RGB_H
#include <stdint.h>
void yuv420_to_rgb565(const uint8_t *y, int ystride, const uint8_t *u, const uint8_t *v, int cstride,
                      int width, int height, uint16_t *out);
#endif
