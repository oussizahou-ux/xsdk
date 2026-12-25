/* ui2d: rounded shapes, soft glows, icons and a picture, drawn on the GPU with one pair of shaders (ui.vert, ui.frag),
 * the way xsdk's own text is (src/text.c). Positions are pixels from the screen's top left, y down. */
#ifndef UI2D_H
#define UI2D_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ICON_FOLDER, ICON_FILE, ICON_COPY, ICON_MOVE, ICON_PASTE, ICON_TRASH, ICON_ZIP, ICON_NEWFOLDER,
    ICON_ALL, ICON_CLEAR, ICON_GLOBE, ICON_SOUND, ICON_EXIT, ICON_CLOSE, ICON_COUNT
};

bool ui_open(void);                       /* false: the shapes can't be drawn, so the text-only look is used */
void ui_close(void);

/* Call after xsdk_present_begin and xsdk_gpu_set_target; call ui_flush before any text that must lie over the shapes,
 * and before the frame's resolve. */
void ui_begin_frame(uint32_t width, uint32_t height);
void ui_flush(void);

void ui_fill(float x, float y, float w, float h, float radius, uint32_t argb);
void ui_ring(float x, float y, float w, float h, float radius, float width, uint32_t argb);
/* A fill whose edge fades over `soft` pixels: a glow when big, with a corner radius at half the side a soft disc. */
void ui_soft(float x, float y, float w, float h, float radius, float soft, uint32_t argb);
void ui_icon(int icon, float x, float y, float size, uint32_t argb);
void ui_wallpaper(void);                  /* the dark gradient behind everything */
void ui_poster(float alpha);

/* A background picture (RGB565, any size) stretched over the whole screen. NULL clears it. */
bool ui_background_set(const uint16_t *pixels, uint32_t width, uint32_t height);
/* Several frames for an animated background, each for its delay in ms. */
bool ui_background_frames(const uint16_t *const *pixels, const uint32_t *delays, int count, uint32_t width, uint32_t height);
/* Moves the animation on by ms milliseconds (call once per frame). */
void ui_background_tick(uint32_t ms);
int ui_background_frame_index(void);
void ui_background_clear(void);
void ui_wallpaper_palette(int palette);   /* the colours of the default background: 0..3 */

/* Text in one of the three built-in fonts (0 sans, 1 mono, 2 serif), Latin-1 only. */
int ui_font_count(void);
int ui_text_width(int font, const char *utf8);
void ui_text(int font, float x, float y, uint32_t argb, const char *utf8);
/* A flag of a language: 0 Tunisia, 1 Algeria, 2 United Kingdom, 3 France, 4 Spain. */
void ui_flag(int index, float x, float y, float w, float h);
/* Arabic text drawn from the picture table: find by the exact string, then draw. -1 when not there. */
int ui_arabic_find(const char *s);
int ui_arabic_width(int index);
void ui_arabic(int index, float x, float y, uint32_t argb);
bool ui_has_background(void);
/* A font file from the drive, as an atlas (userfont.h): uploaded once, drawn with ui_user_text. */
struct UserFontAtlas;
bool ui_user_font_set(const struct UserFontAtlas *a);
void ui_user_font_clear(void);
bool ui_user_font_ready(void);
int ui_user_text_width(const char *utf8);
void ui_user_text(float x, float y, uint32_t argb, const char *utf8);
void ui_background(void);              /* the start screen's picture, centred, full height */

/* Pictures from the built-in table: album covers and the controller buttons. */
enum { PIC_COVER0 = 0, PIC_BUTTON0 = 8 };    /* covers 0..7, buttons 0..9 (index within each group) */
int ui_cover_count(void);
const char *ui_cover_name(int index);
int ui_button_count(void);
void ui_cover(int index, float x, float y, float size, float radius, float alpha);
void ui_button(int index, float x, float y, float size, float alpha);
void ui_button_tint(int index, float x, float y, float size, uint32_t argb);
/* The folder icon made from a picture (64x64 RGBA). */
bool ui_custom_icon_set(const uint8_t *rgba64);
bool ui_has_custom_icon(void);
void ui_custom_icon(float x, float y, float size, uint32_t argb);

#ifdef __cplusplus
}
#endif
#endif
