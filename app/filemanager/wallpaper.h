/* wallpaper: reads a PNG or GIF file and makes the 640x360 RGB565 picture the background uses. */
#ifndef WALLPAPER_H
#define WALLPAPER_H

#include <stddef.h>
#include <stdint.h>

#define WALL_W 640
#define WALL_H 360

#ifdef __cplusplus
extern "C" {
#endif

/* Decodes the first frame of a PNG or GIF file into out (WALL_W*WALL_H RGB565). 0 on success, else an error code. */
int wallpaper_decode_file(const char *path, uint16_t *out);
/* One frame of a picture: 640x360 RGB565, and how long it stays (0 for a still picture). */
typedef struct { uint16_t *px; uint32_t delay_ms; } WallFrame;
/* Reads a PNG (one frame) or a GIF (up to max frames, spread over the whole animation). Returns the frame count, or an error. */
int wallpaper_decode_anim(const char *path, WallFrame *frames, int max);
void wallpaper_free_frames(WallFrame *frames, int count);
/* A picture as a folder icon: 64x64 RGBA, the background removed. rgba64 must hold 64*64*4 bytes. */
int wallpaper_decode_icon(const char *path, uint8_t *rgba64);
/* A short text for an error code, for the status line. */
const char *wallpaper_error_text(int code);

#ifdef __cplusplus
}
#endif
#endif
