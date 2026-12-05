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
/* A short text for an error code, for the status line. */
const char *wallpaper_error_text(int code);

#ifdef __cplusplus
}
#endif
#endif
