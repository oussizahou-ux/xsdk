/* picture: shrinks an RGBA picture to the size of a background and packs it as RGB565 (what the console draws). */
#ifndef PICTURE_H
#define PICTURE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Box-filter shrink of src (sw x sh RGBA) into dst (dw x dh RGB565). Transparent pixels are blended over black. */
void picture_to_rgb565(const uint8_t *src, uint32_t sw, uint32_t sh, uint16_t *dst, uint32_t dw, uint32_t dh);

#ifdef __cplusplus
}
#endif
#endif
