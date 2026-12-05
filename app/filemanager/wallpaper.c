#include "wallpaper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gif.h"
#include "picture.h"
#include "png.h"

/* each decoder has its own range, so the codes never clash: PNG errors are -200 - n, GIF errors -300 - n */
enum { WALL_ERR_OPEN = -100, WALL_ERR_NOMEM = -101, WALL_ERR_TYPE = -102, WALL_ERR_DAMAGED = -103, WALL_PNG = -200, WALL_GIF = -300 };

const char *wallpaper_error_text(int code)
{
    if (code == WALL_ERR_OPEN) return "cannot read the file";
    if (code == WALL_ERR_NOMEM) return "not enough memory for this picture";
    if (code == WALL_ERR_TYPE) return "only PNG and GIF pictures";
    if (code == WALL_ERR_DAMAGED) return "the picture is damaged";
    if (code == WALL_PNG - 2) return "this kind of PNG is not supported (use 8-bit)";
    if (code <= WALL_PNG && code > WALL_PNG - 10) return "the picture is damaged";
    if (code <= WALL_GIF && code > WALL_GIF - 10) return "the picture is damaged";
    return "the picture could not be opened";
}

int wallpaper_decode_file(const char *path, uint16_t *out)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return WALL_ERR_OPEN;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return WALL_ERR_OPEN; }
    uint8_t *data = (uint8_t *)malloc((size_t)n);
    if (!data) { fclose(f); return WALL_ERR_NOMEM; }
    if (fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return WALL_ERR_OPEN; }
    fclose(f);

    int rc;
    uint8_t *rgba = NULL;
    uint32_t w = 0, h = 0;
    if (n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) {
        rc = png_decode(data, (size_t)n, &rgba, &w, &h);
        if (rc) { free(data); return WALL_PNG + rc; }
    } else if (n >= 6 && !memcmp(data, "GIF8", 4)) {
        GifAnim a;
        rc = gif_decode(data, (size_t)n, &a);
        if (rc) { free(data); return WALL_GIF + rc; }
        w = a.width; h = a.height;
        rgba = (uint8_t *)malloc((size_t)w * h * 4);
        if (!rgba) { gif_free(&a); free(data); return WALL_ERR_NOMEM; }
        memcpy(rgba, a.frames[0], (size_t)w * h * 4);       /* the first frame for now */
        gif_free(&a);
    } else {
        /* the name says picture, but the bytes are not a PNG or GIF: damaged, or not a picture at all */
        free(data);
        return WALL_ERR_DAMAGED;
    }
    free(data);
    picture_to_rgb565(rgba, w, h, out, WALL_W, WALL_H);
    free(rgba);
    return 0;
}
