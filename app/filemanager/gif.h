/* gif: decodes GIF87a/89a into composited RGBA frames (each the full logical screen). Memory only. */
#ifndef GIF_H
#define GIF_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { GIF_OK = 0, GIF_ERR_FORMAT = -1, GIF_ERR_DATA = -2, GIF_ERR_NOMEM = -3 };

typedef struct {
    uint32_t width, height;
    uint32_t frame_count;
    uint8_t **frames;          /* RGBA, width*height*4 each */
    uint16_t *delays_ms;       /* per frame */
} GifAnim;

int gif_decode(const uint8_t *data, size_t size, GifAnim *out);
void gif_free(GifAnim *a);

#ifdef __cplusplus
}
#endif
#endif
