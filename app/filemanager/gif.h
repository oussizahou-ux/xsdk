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

/* Called once per composited frame (RGBA, width*height*4, the frame is freed after the call). Non-zero stops it. */
typedef int (*GifFrameFn)(void *ctx, const uint8_t *rgba, uint32_t width, uint32_t height, uint16_t delay_ms, uint32_t index);
/* Decodes frame by frame, without keeping them: for animations too big to hold. */
int gif_stream(const uint8_t *data, size_t size, GifFrameFn fn, void *ctx, uint32_t *width, uint32_t *height);
void gif_free(GifAnim *a);

#ifdef __cplusplus
}
#endif
#endif
