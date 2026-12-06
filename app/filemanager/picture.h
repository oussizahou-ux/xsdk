/* picture: shrinks an RGBA picture to the size of a background and packs it as RGB565 (what the console draws). */
#ifndef PICTURE_H
#define PICTURE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Box-filter shrink of src (sw x sh RGBA) into dst (dw x dh RGB565). Transparent pixels are blended over black. */
void picture_to_rgb565(const uint8_t *src, uint32_t sw, uint32_t sh, uint16_t *dst, uint32_t dw, uint32_t dh);

/* Box-filter shrink of src (sw x sh RGBA) into dst (dw x dh RGBA), keeping the alpha. */
void picture_to_rgba(const uint8_t *src, uint32_t sw, uint32_t sh, uint8_t *dst, uint32_t dw, uint32_t dh);
/* Removes the background of an RGBA picture: pixels on the edge that match the corner colour (within tol per channel),
 * and the ones joined to them, become transparent. Returns how many pixels were cleared. */
uint32_t picture_cut_background(uint8_t *rgba, uint32_t w, uint32_t h, int tol);

#ifdef __cplusplus
}
#endif
#endif
