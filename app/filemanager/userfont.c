#include "userfont.h"

#include <stdlib.h>
#include <string.h>

#include "fontcff.h"

int userfont_build(const uint8_t *data, unsigned long len, UserFontAtlas *out)
{
    if (!data || !out) return -1;
    memset(out, 0, sizeof *out);
    FontFile *ff = font_open(data, (size_t)len);
    if (!ff) return -1;
    out->ascent = (int)(USERFONT_PX * 0.8f + 0.5f);
    FontGlyph gl[256];
    memset(gl, 0, sizeof gl);
    int ok[256];
    memset(ok, 0, sizeof ok);
    for (int c = 32; c < 256; c++) {
        if (font_render(ff, (uint32_t)c, (float)USERFONT_PX, &gl[c]) == 0) ok[c] = 1;
    }
    font_close(ff);
    int x = 1, y = 1, shelf = 0;
    for (int c = 32; c < 256; c++) {
        if (!ok[c] || gl[c].w == 0 || gl[c].h == 0) continue;
        if (x + gl[c].w + 1 > USERFONT_ATLAS_W) { x = 1; y += shelf + 1; shelf = 0; }
        if (gl[c].h > shelf) shelf = gl[c].h;
        out->g[c].x = x;
        out->g[c].y = y;
        out->g[c].w = gl[c].w;
        out->g[c].h = gl[c].h;
        x += gl[c].w + 1;
    }
    out->ah = y + shelf + 2;
    out->aw = USERFONT_ATLAS_W;
    out->pix = calloc((size_t)out->aw * (size_t)out->ah, 1);
    if (!out->pix) { userfont_free(out); return -1; }
    for (int c = 32; c < 256; c++) {
        if (!ok[c]) continue;
        UserGlyph *u = &out->g[c];
        u->adv = gl[c].advance;
        if (u->w) {
            u->bx = gl[c].left;
            u->by = out->ascent - gl[c].top;
            for (int r = 0; r < u->h; r++)
                memcpy(out->pix + (size_t)(u->y + r) * out->aw + u->x, gl[c].alpha + (size_t)r * u->w, (size_t)u->w);
        }
        font_glyph_free(&gl[c]);
    }
    return 0;
}

void userfont_free(UserFontAtlas *a)
{
    if (!a) return;
    free(a->pix);
    memset(a, 0, sizeof *a);
}
