/* fontcff: reads an OpenType font (TrueType or CFF outlines) from memory and draws one character as an
 * anti-aliased alpha bitmap. Memory only; no file access. */
#ifndef FONTCFF_H
#define FONTCFF_H
#include <stddef.h>
#include <stdint.h>

typedef struct FontFile FontFile;

typedef struct {
    uint8_t *alpha;      /* w*h coverage, 0..255, row by row (free with font_glyph_free) */
    int w, h;            /* bitmap size in pixels */
    int left;            /* x of the bitmap's left edge, from the pen position */
    int top;             /* y of the bitmap's top edge, from the baseline (up is positive) */
    float advance;       /* how far the pen moves, in pixels */
} FontGlyph;

/* returns NULL if the data is not a font this module reads */
FontFile *font_open(const uint8_t *data, size_t len);
void font_close(FontFile *f);
/* draws character `cp` at `px` pixels per em; returns 0 on success, -1 when there is no such character */
int font_render(FontFile *f, uint32_t cp, float px, FontGlyph *out);
void font_glyph_free(FontGlyph *g);
/* the em size of the font (units per em) */
int font_units_per_em(const FontFile *f);

#endif
