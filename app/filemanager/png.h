/* png: decodes 8-bit PNG (gray, gray+alpha, RGB, RGBA, palette) into RGBA8888 pixels. Memory only. */
#ifndef PNG_H
#define PNG_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { PNG_OK = 0, PNG_ERR_FORMAT = -1, PNG_ERR_UNSUPPORTED = -2, PNG_ERR_NOMEM = -3, PNG_ERR_DATA = -4 };

/* Decodes the file in data[0..size). On success *out is a malloc'd buffer of width*height*4 bytes (RGBA). */
int png_decode(const uint8_t *data, size_t size, uint8_t **out, uint32_t *width, uint32_t *height);

#ifdef __cplusplus
}
#endif
#endif
