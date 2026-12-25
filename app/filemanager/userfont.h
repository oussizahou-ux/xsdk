/* userfont: builds the glyph atlas of a font file from the drive (TTF or OTF), for drawing with the UI. */
#ifndef USERFONT_H
#define USERFONT_H
#include <stdint.h>

#define USERFONT_PX 20
#define USERFONT_ATLAS_W 512

typedef struct {
    int x, y, w, h;
    int bx, by;
    float adv;
} UserGlyph;

struct UserFontAtlas {
    uint8_t *pix;
    int aw, ah;
    int ascent;
    UserGlyph g[256];
};
typedef struct UserFontAtlas UserFontAtlas;

int userfont_build(const uint8_t *data, unsigned long len, UserFontAtlas *out);
void userfont_free(UserFontAtlas *a);

#endif
