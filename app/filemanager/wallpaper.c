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

/* ------------------------------------------------------------ animated pictures */

typedef struct {
    uint16_t *px;
    uint32_t delay_ms;
} AnimCollect;

static int count_frame(void *c, const uint8_t *rgba, uint32_t fw, uint32_t fh, uint16_t d, uint32_t i)
{
    (void)rgba; (void)fw; (void)fh; (void)d; (void)i;
    (*(uint32_t *)c)++;
    return 0;
}

typedef struct {
    WallFrame *out;
    int max;
    uint32_t step, index, kept;
    uint32_t pending_delay;
} Keep;

static int keep_frame(void *c, const uint8_t *rgba, uint32_t fw, uint32_t fh, uint16_t d, uint32_t i)
{
    Keep *k = (Keep *)c;
    k->pending_delay += d;
    if (i % k->step == 0 && (int)k->kept < k->max) {
        uint16_t *px = (uint16_t *)malloc(WALL_W * WALL_H * 2);
        if (!px) return 1;
        picture_to_rgb565(rgba, fw, fh, px, WALL_W, WALL_H);
        k->out[k->kept].px = px;
        k->out[k->kept].delay_ms = k->pending_delay ? k->pending_delay : 100;
        k->kept++;
        k->pending_delay = 0;
    }
    return 0;
}

void wallpaper_free_frames(WallFrame *frames, int count)
{
    for (int i = 0; i < count; i++)
        free(frames[i].px);
}

/* Reads a PNG (one frame) or a GIF (up to max frames, evenly spread over the animation) into frames.
 * Returns the number of frames, or a negative error code. */
int wallpaper_decode_anim(const char *path, WallFrame *frames, int max)
{
    FILE *f = fopen(path, "rb");
    if (!f) return WALL_ERR_OPEN;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return WALL_ERR_OPEN; }
    uint8_t *data = (uint8_t *)malloc((size_t)n);
    if (!data) { fclose(f); return WALL_ERR_NOMEM; }
    if (fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return WALL_ERR_OPEN; }
    fclose(f);
    int count = 0;
    if (n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) {
        static uint16_t tmp[1];
        (void)tmp;
        uint8_t *rgba = NULL;
        uint32_t pw = 0, ph = 0;
        int rc = png_decode(data, (size_t)n, &rgba, &pw, &ph);
        free(data);
        if (rc) return WALL_PNG + rc;
        frames[0].px = (uint16_t *)malloc(WALL_W * WALL_H * 2);
        if (!frames[0].px) { free(rgba); return WALL_ERR_NOMEM; }
        picture_to_rgb565(rgba, pw, ph, frames[0].px, WALL_W, WALL_H);
        frames[0].delay_ms = 0;
        free(rgba);
        return 1;
    }
    if (!(n >= 6 && !memcmp(data, "GIF8", 4))) {
        free(data);
        return WALL_ERR_DAMAGED;
    }
    uint32_t total = 0, gw = 0, gh = 0;
    int rc = gif_stream(data, (size_t)n, count_frame, &total, &gw, &gh);
    if (rc || total == 0) { free(data); return rc ? WALL_GIF + rc : WALL_ERR_DAMAGED; }
    Keep k = { frames, max < 1 ? 1 : max, total > (uint32_t)max ? (total + (uint32_t)max - 1) / (uint32_t)max : 1, 0, 0, 0 };
    rc = gif_stream(data, (size_t)n, keep_frame, &k, &gw, &gh);
    free(data);
    if (rc) { wallpaper_free_frames(frames, (int)k.kept); return WALL_GIF + rc; }
    count = (int)k.kept;
    return count;
}

/* A picture as a folder icon: the first frame of a PNG or GIF, 64x64 RGBA, its background removed. */
int wallpaper_decode_icon(const char *path, uint8_t *rgba64)
{
    WallFrame fr[1];
    /* the picture as a 640x360 frame is not what an icon needs: decode the full picture here */
    FILE *f = fopen(path, "rb");
    if (!f) return WALL_ERR_OPEN;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    if (n <= 0) { fclose(f); return WALL_ERR_OPEN; }
    uint8_t *data = (uint8_t *)malloc((size_t)n);
    if (!data) { fclose(f); return WALL_ERR_NOMEM; }
    if (fread(data, 1, (size_t)n, f) != (size_t)n) { free(data); fclose(f); return WALL_ERR_OPEN; }
    fclose(f);
    uint8_t *full = NULL;
    uint32_t fw = 0, fh = 0;
    int rc = 0;
    if (n >= 8 && !memcmp(data, "\x89PNG\r\n\x1a\n", 8)) {
        rc = png_decode(data, (size_t)n, &full, &fw, &fh);
        if (rc) { free(data); return WALL_PNG + rc; }
    } else if (n >= 6 && !memcmp(data, "GIF8", 4)) {
        GifAnim a;
        rc = gif_decode(data, (size_t)n, &a);
        if (rc) { free(data); return WALL_GIF + rc; }
        fw = a.width; fh = a.height;
        full = (uint8_t *)malloc((size_t)fw * fh * 4);
        if (!full) { gif_free(&a); free(data); return WALL_ERR_NOMEM; }
        memcpy(full, a.frames[0], (size_t)fw * fh * 4);
        gif_free(&a);
    } else {
        free(data);
        return WALL_ERR_DAMAGED;
    }
    free(data);
    (void)fr;
    picture_to_rgba(full, fw, fh, rgba64, 64, 64);
    free(full);
    picture_cut_background(rgba64, 64, 64, 40);
    return 0;
}
