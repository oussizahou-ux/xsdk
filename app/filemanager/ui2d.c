/* ui2d: see ui2d.h. It follows xsdk's own text drawing (src/text.c): a ring of vertex memory in blocks, each block
 * reused once the GPU has passed the fence queued when the block was left, quads drawn with one indexed draw. */
#include "ui2d.h"
#include "userfont.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "xsdk/gpu.h"
#include "xsdk/kernel.h"
#include "xsdk/log.h"
#include "xsdk/shader.h"
#include "xsdk/texture.h"

#include "FILES_oussi_shaders.h"
#include "buttons_data.h"
#include "font_mono.h"
#include "font_sans.h"
#include "font_serif.h"
#include "flags_data.h"
#include "arabic_data.h"
#include "covers_data.h"
#include "icons_data.h"
#include "poster_data.h"

enum {
    BG_MAX = 40,            /* the most frames of an animated background */
    /* A corner: position (2), colour (4), texture coordinate (2), local position and half size (4), parameters (4). */
    CORNER_FLOATS = 16,
    STRIDE_BYTES = CORNER_FLOATS * 4,
    QUAD_FLOATS = 4 * CORNER_FLOATS,
    QUAD_BYTES = QUAD_FLOATS * 4,
    BLOCK_QUADS = 256,
    RING_BLOCKS = 6,
    RING_BYTES = BLOCK_QUADS * QUAD_BYTES * RING_BLOCKS,
    INDICES_PER_QUAD = 6,
    WAIT_TIMEOUT_MS = 1000,
    TEXTURE_ICONS = 0,
    TEXTURE_POSTER = 1,
    TEXTURE_COVER0 = 2,
    TEXTURE_BUTTON0 = 2 + COVER_COUNT,
    TEXTURE_BACKGROUND = TEXTURE_BUTTON0 + BUTTON_COUNT,
    TEXTURE_FONT0 = TEXTURE_BACKGROUND + 1,
    TEXTURE_FLAG0 = TEXTURE_FONT0 + 3,
    TEXTURE_ARABIC = TEXTURE_FLAG0 + FLAG_COUNT,
    TEXTURE_CUSTOM = TEXTURE_ARABIC + 1,
    TEXTURE_USERFONT = TEXTURE_CUSTOM + 1
};

static const uint32_t quad_indices[INDICES_PER_QUAD] = { 0, 1, 2, 2, 1, 3 };

/* The shader inputs by location (ui.vert): 0 position, 1 colour, 2 to 4 the texture coordinates 0 to 2. */
static const XsdkVertexElement layout[] = {
    { .usage = XSDK_USAGE_POSITION, .usage_index = 0, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 0 },
    { .usage = XSDK_USAGE_COLOR, .usage_index = 0, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 8 },
    { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 0, .format = XSDK_VERTEX_FLOAT2, .offset_bytes = 24 },
    { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 1, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 32 },
    { .usage = XSDK_USAGE_TEXCOORD, .usage_index = 2, .format = XSDK_VERTEX_FLOAT4, .offset_bytes = 48 },
};

typedef struct {
    bool open;
    XsdkTexture icons;
    XsdkTexture poster;
    XsdkTexture covers[COVER_COUNT];
    XsdkTexture bg[BG_MAX];
    uint32_t bg_delay[BG_MAX];
    int bg_count, bg_cur;
    uint32_t bg_acc;
    XsdkTexture fonts[3];
    XsdkTexture flags[FLAG_COUNT];
    XsdkTexture arabic;
    XsdkTexture custom_icon;
    bool has_custom_icon;
    XsdkTexture userfont;
    bool has_userfont;
    UserGlyph uglyph[256];
    int uascent, uw, uh;
    XsdkTexture buttons[BUTTON_COUNT];
    XsdkSamplerState sampler;
    XsdkShader vertex;
    XsdkShader pixel;
    volatile uint32_t *ring;
    uint32_t ring_address;
    XsdkRepeatedIndices indices;
    XsdkBlendState blend;
    XsdkDepthStencilState depth_stencil;
    XsdkRasterState raster;
    uint32_t block;
    uint32_t block_quads;
    uint32_t drawn;
    uint32_t fences[RING_BLOCKS];
    float to_clip[4];
    int bound;
} Ui;

static Ui ui;

/* ------------------------------------------------------------ setup */

static NTSTATUS make_textures(void)
{
    NTSTATUS st = xsdk_texture_create(&ui.icons, XSDK_FORMAT_R8, ICONS_WIDTH, ICONS_HEIGHT, 1, true);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("ui: icons texture failed: 0x%08X", (unsigned)st);
        return st;
    }
    xsdk_texture_upload(&ui.icons, 0, icons_r8, ICONS_WIDTH);
    xsdk_gpu_invalidate(ui.icons.address, ui.icons.size_bytes);

    st = xsdk_texture_create(&ui.poster, XSDK_FORMAT_DXT1, POSTER_WIDTH, POSTER_HEIGHT, 1, true);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("ui: poster texture failed: 0x%08X", (unsigned)st);
        xsdk_texture_free(&ui.icons);
        return st;
    }
    xsdk_texture_upload(&ui.poster, 0, poster_dxt1, POSTER_ROW_BYTES);
    xsdk_gpu_invalidate(ui.poster.address, ui.poster.size_bytes);

    {
        const uint8_t *atlas[3] = { font_sans_atlas, font_mono_atlas, font_serif_atlas };
        const uint32_t aw[3] = { FONT_SANS_W, FONT_MONO_W, FONT_SERIF_W };
        const uint32_t ah[3] = { FONT_SANS_H_PX, FONT_MONO_H_PX, FONT_SERIF_H_PX };
        for (int i = 0; i < 3; i++) {
            st = xsdk_texture_create(&ui.fonts[i], XSDK_FORMAT_R8, aw[i], ah[i], 1, true);
            if (!NT_SUCCESS(st))
                return st;
            xsdk_texture_upload(&ui.fonts[i], 0, atlas[i], aw[i]);
            xsdk_gpu_invalidate(ui.fonts[i].address, ui.fonts[i].size_bytes);
        }
    }
    for (int i = 0; i < COVER_COUNT; i++) {
        st = xsdk_texture_create(&ui.covers[i], XSDK_FORMAT_DXT1, COVER_SIDE, COVER_SIDE, 1, true);
        if (!NT_SUCCESS(st))
            return st;
        xsdk_texture_upload(&ui.covers[i], 0, cover_data[i], (COVER_SIDE / 4) * 8);
        xsdk_gpu_invalidate(ui.covers[i].address, ui.covers[i].size_bytes);
    }
    st = xsdk_texture_create(&ui.arabic, XSDK_FORMAT_R8, AR_ATLAS_W, AR_ATLAS_H, 1, true);
    if (!NT_SUCCESS(st))
        return st;
    xsdk_texture_upload(&ui.arabic, 0, arabic_atlas, AR_ATLAS_W);
    xsdk_gpu_invalidate(ui.arabic.address, ui.arabic.size_bytes);
    for (int i = 0; i < FLAG_COUNT; i++) {
        st = xsdk_texture_create(&ui.flags[i], XSDK_FORMAT_DXT1, FLAG_W, FLAG_H, 1, true);
        if (!NT_SUCCESS(st))
            return st;
        xsdk_texture_upload(&ui.flags[i], 0, flag_data[i], (FLAG_W / 4) * 8);
        xsdk_gpu_invalidate(ui.flags[i].address, ui.flags[i].size_bytes);
    }
    for (int i = 0; i < BUTTON_COUNT; i++) {
        st = xsdk_texture_create(&ui.buttons[i], XSDK_FORMAT_R8G8B8A8, BUTTON_SIDE, BUTTON_SIDE, 1, true);
        if (!NT_SUCCESS(st))
            return st;
        xsdk_texture_upload(&ui.buttons[i], 0, button_data[i], BUTTON_SIDE * 4);
        xsdk_gpu_invalidate(ui.buttons[i].address, ui.buttons[i].size_bytes);
    }

    const XsdkSampler sampler = { .mag_filter = XSDK_FILTER_LINEAR,
        .min_filter = XSDK_FILTER_LINEAR,
        .mip_filter = XSDK_FILTER_POINT,
        .address_u = XSDK_ADDRESS_CLAMP,
        .address_v = XSDK_ADDRESS_CLAMP,
        .address_w = XSDK_ADDRESS_CLAMP };
    xsdk_texture_sampler_state(&ui.sampler, &sampler);
    return STATUS_SUCCESS;
}

static NTSTATUS load_shaders(void)
{
    NTSTATUS st = xsdk_shader_load(&ui.vertex, ui_vert.container, ui_vert.container_bytes);
    if (NT_SUCCESS(st))
        st = xsdk_shader_load(&ui.pixel, ui_frag.container, ui_frag.container_bytes);
    if (NT_SUCCESS(st))
        st = xsdk_shader_set_vertex_layout(
            &ui.vertex, layout, sizeof layout / sizeof layout[0], (const uint32_t[]){ STRIDE_BYTES });
    if (!NT_SUCCESS(st))
        xsdk_log_write("ui: loading the shaders failed: 0x%08X", (unsigned)st);
    return st;
}

static NTSTATUS make_ring(void)
{
    const uint32_t index_bytes = xsdk_gpu_repeated_index_bytes(quad_indices, INDICES_PER_QUAD, BLOCK_QUADS);
    ui.ring = xsdk_gpu_alloc(RING_BYTES + index_bytes);
    if (!ui.ring) {
        xsdk_log_write("ui: xsdk_gpu_alloc(%u) failed", (unsigned)(RING_BYTES + index_bytes));
        return STATUS_NO_MEMORY;
    }
    ui.ring_address = xsdk_gpu_address(ui.ring);
    xsdk_gpu_repeat_indices(&ui.indices, ui.ring + RING_BYTES / 4, quad_indices, INDICES_PER_QUAD, BLOCK_QUADS);
    if (ui.indices.copies != BLOCK_QUADS || ui.indices.indices_32_bit) {
        xsdk_log_write("ui: unexpected index list (%u copies)", (unsigned)ui.indices.copies);
        xsdk_gpu_free(ui.ring);
        ui.ring = NULL;
        return STATUS_UNSUCCESSFUL;
    }
    xsdk_gpu_invalidate(ui.indices.address, index_bytes);
    return STATUS_SUCCESS;
}

static void release(void)
{
    if (ui.has_userfont) { xsdk_texture_free(&ui.userfont); ui.has_userfont = false; }
    if (ui.ring)
        xsdk_gpu_free(ui.ring);
    for (int i = 0; i < ui.bg_count; i++)
        xsdk_texture_free(&ui.bg[i]);
    xsdk_shader_free(&ui.pixel);
    xsdk_shader_free(&ui.vertex);
    for (int i = 0; i < 3; i++)
        xsdk_texture_free(&ui.fonts[i]);
    for (int i = 0; i < COVER_COUNT; i++)
        xsdk_texture_free(&ui.covers[i]);
    for (int i = 0; i < BUTTON_COUNT; i++)
        xsdk_texture_free(&ui.buttons[i]);
    for (int i = 0; i < FLAG_COUNT; i++)
        xsdk_texture_free(&ui.flags[i]);
    xsdk_texture_free(&ui.arabic);
    if (ui.has_custom_icon)
        xsdk_texture_free(&ui.custom_icon);
    for (int i = 0; i < ui.bg_count; i++)
        xsdk_texture_free(&ui.bg[i]);
    xsdk_texture_free(&ui.poster);
    xsdk_texture_free(&ui.icons);
    memset(&ui, 0, sizeof ui);
}

bool ui_open(void)
{
    if (ui.open)
        return true;
    memset(&ui, 0, sizeof ui);
    NTSTATUS st = make_textures();
    if (!NT_SUCCESS(st))
        return false;
    st = load_shaders();
    if (NT_SUCCESS(st))
        st = make_ring();
    if (!NT_SUCCESS(st)) {
        release();
        return false;
    }
    /* Over what is drawn, by the colour's alpha. */
    const XsdkBlend blend = { .color_source = XSDK_BLEND_SRC_ALPHA,
        .color_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA,
        .color_op = XSDK_BLEND_OP_ADD,
        .alpha_source = XSDK_BLEND_ONE,
        .alpha_dest = XSDK_BLEND_ONE_MINUS_SRC_ALPHA,
        .alpha_op = XSDK_BLEND_OP_ADD,
        .write_mask = XSDK_WRITE_ALL };
    xsdk_gpu_blend_state(&ui.blend, &blend);
    xsdk_gpu_depth_stencil_state(&ui.depth_stencil, &(const XsdkDepthStencil){ .depth_test = false });
    xsdk_gpu_raster_state(&ui.raster, &(const XsdkRaster){ .cull = XSDK_CULL_NONE });
    ui.open = true;
    return true;
}

void ui_close(void)
{
    if (!ui.open)
        return;
    const NTSTATUS st = xsdk_gpu_wait(xsdk_gpu_fence(), WAIT_TIMEOUT_MS);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("ui: the GPU didn't finish: 0x%08X; keeping its memory", (unsigned)st);
        return;
    }
    release();
}

/* ------------------------------------------------------------ drawing */

static float channel(uint32_t value) { return (float)(value & 0xFF) / 255.0f; }

static const XsdkTexture *texture_of(int which)
{
    if (which == TEXTURE_ICONS) return &ui.icons;
    if (which == TEXTURE_POSTER) return &ui.poster;
    if (which == TEXTURE_BACKGROUND) return &ui.bg[ui.bg_cur];
    if (which == TEXTURE_ARABIC) return &ui.arabic;
    if (which == TEXTURE_USERFONT) return &ui.userfont;
    if (which == TEXTURE_CUSTOM) return &ui.custom_icon;
    if (which >= TEXTURE_FLAG0) return &ui.flags[which - TEXTURE_FLAG0];
    if (which >= TEXTURE_FONT0) return &ui.fonts[which - TEXTURE_FONT0];
    if (which >= TEXTURE_COVER0 && which < TEXTURE_BUTTON0) return &ui.covers[which - TEXTURE_COVER0];
    return &ui.buttons[which - TEXTURE_BUTTON0];
}

static void set_state(void)
{
    xsdk_gpu_set_shaders(&ui.vertex, &ui.pixel);
    xsdk_built_shader_set_literals(&ui_vert);
    xsdk_built_shader_set_literals(&ui_frag);
    xsdk_gpu_set_vertex_constants(UI_VERT_PUSH, ui.to_clip, UI_VERT_PUSH_REGISTERS);
    xsdk_gpu_set_texture(UI_FRAG_SAMPLER_0_0, texture_of(ui.bound), &ui.sampler);
    xsdk_gpu_set_blend(&ui.blend);
    xsdk_gpu_set_depth_stencil(&ui.depth_stencil);
    xsdk_gpu_set_raster(&ui.raster);
}

/* Draws the quads written since the last draw. */
static void draw_pending(void)
{
    const uint32_t count = ui.block_quads - ui.drawn;
    if (!count)
        return;
    set_state();
    const uint32_t address = ui.ring_address + (ui.block * BLOCK_QUADS + ui.drawn) * QUAD_BYTES;
    xsdk_gpu_invalidate(address, count * QUAD_BYTES);
    xsdk_gpu_set_vertices(0, address, count * QUAD_BYTES);
    xsdk_gpu_draw_indexed(XSDK_PRIMITIVE_TRIANGLE_LIST, ui.indices.address, count * INDICES_PER_QUAD, false);
    ui.drawn = ui.block_quads;
}

/* Leaving a block queues a fence for it; the next is written only once the GPU has passed its own. */
static void next_block(void)
{
    ui.fences[ui.block] = xsdk_gpu_fence();
    ui.block = (ui.block + 1) % RING_BLOCKS;
    ui.block_quads = 0;
    ui.drawn = 0;
    const NTSTATUS st = xsdk_gpu_wait(ui.fences[ui.block], WAIT_TIMEOUT_MS);
    if (!NT_SUCCESS(st))
        xsdk_log_write("ui: waiting for the ring's next block failed: 0x%08X", (unsigned)st);
}

void ui_begin_frame(uint32_t width, uint32_t height)
{
    /* Pixels from the viewport's top left to clip space, y up. */
    ui.to_clip[0] = 2.0f / (float)width;
    ui.to_clip[1] = -2.0f / (float)height;
    ui.to_clip[2] = -1.0f;
    ui.to_clip[3] = 1.0f;
    ui.bound = TEXTURE_ICONS;
}

void ui_flush(void)
{
    if (ui.open)
        draw_pending();
}

static void use_texture(int which)
{
    if (ui.bound != which) {
        draw_pending();
        ui.bound = which;
    }
}

static inline void store(volatile uint32_t *p, float value)
{
    union { float f; uint32_t u; } c = { value };
    *p = c.u;
}

static void put_quad(float x0, float y0, float x1, float y1, const float color[4], float u0, float v0, float u1,
    float v1, float cx, float cy, float hw, float hh, float radius, float ring, float soft, float mode)
{
    if (ui.block_quads == BLOCK_QUADS) {
        draw_pending();
        next_block();
    }
    volatile uint32_t *const quad = &ui.ring[(ui.block * BLOCK_QUADS + ui.block_quads) * QUAD_FLOATS];
    const float xs[4] = { x0, x1, x0, x1 };
    const float ys[4] = { y0, y0, y1, y1 };
    const float us[4] = { u0, u1, u0, u1 };
    const float vs[4] = { v0, v0, v1, v1 };
    for (int i = 0; i < 4; i++) {
        volatile uint32_t *const v = quad + i * CORNER_FLOATS;
        store(v + 0, xs[i]);
        store(v + 1, ys[i]);
        store(v + 2, color[0]);
        store(v + 3, color[1]);
        store(v + 4, color[2]);
        store(v + 5, color[3]);
        store(v + 6, us[i]);
        store(v + 7, vs[i]);
        store(v + 8, xs[i] - cx);
        store(v + 9, ys[i] - cy);
        store(v + 10, hw);
        store(v + 11, hh);
        store(v + 12, radius);
        store(v + 13, ring);
        store(v + 14, soft);
        store(v + 15, mode);
    }
    ui.block_quads++;
}

static void shape(float x, float y, float w, float h, float radius, float ring, float soft, uint32_t argb)
{
    if (!ui.open)
        return;
    const float limit = (w < h ? w : h) * 0.5f;
    if (radius > limit)
        radius = limit;
    if (radius < 0.0f)
        radius = 0.0f;
    const float pad = (soft > 1.0f ? soft : 1.0f) + 2.0f;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    use_texture(TEXTURE_ICONS);
    put_quad(x - pad, y - pad, x + w + pad, y + h + pad, color, 0.0f, 0.0f, 0.0f, 0.0f, x + w * 0.5f, y + h * 0.5f,
        w * 0.5f, h * 0.5f, radius, ring, soft, 0.0f);
}

void ui_fill(float x, float y, float w, float h, float radius, uint32_t argb)
{
    shape(x, y, w, h, radius, 0.0f, 1.0f, argb);
}

void ui_ring(float x, float y, float w, float h, float radius, float width, uint32_t argb)
{
    shape(x, y, w, h, radius, width, 1.0f, argb);
}

void ui_soft(float x, float y, float w, float h, float radius, float soft, uint32_t argb)
{
    shape(x, y, w, h, radius, 0.0f, soft, argb);
}

void ui_icon(int icon, float x, float y, float size, uint32_t argb)
{
    if (!ui.open || icon < 0 || icon >= ICON_COUNT)
        return;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    const float u0 = (float)(icon * ICONS_CELL) / (float)ICONS_WIDTH;
    const float u1 = (float)((icon + 1) * ICONS_CELL) / (float)ICONS_WIDTH;
    const float v1 = (float)ICONS_CELL / (float)ICONS_HEIGHT;
    use_texture(TEXTURE_ICONS);
    put_quad(x, y, x + size, y + size, color, u0, 0.0f, u1, v1, x + size * 0.5f, y + size * 0.5f, size, size, 0.0f,
        0.0f, 1.0f, 1.0f);
}

static int wall_palette;                 /* 0 default, 1 deep blue, 2 warm, 3 mint */
void ui_wallpaper_palette(int p) { wall_palette = p < 0 ? 0 : (p > 3 ? 0 : p); }

void ui_wallpaper(void)
{
    if (!ui.open)
        return;
    if (wall_palette == 1) {
        ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF050B1C);
        ui_soft(-300.0f, -360.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0xB01F5FD0);
        ui_soft(620.0f, 140.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0x90163E9A);
        return;
    }
    if (wall_palette == 2) {
        ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF1A0B0A);
        ui_soft(-320.0f, -380.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0xB0E0703A);
        ui_soft(640.0f, 120.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0x90B0306A);
        return;
    }
    if (wall_palette == 3) {
        ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF061412);
        ui_soft(-300.0f, -380.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0xB0129A74);
        ui_soft(640.0f, 140.0f, 1000.0f, 1000.0f, 500.0f, 680.0f, 0x9015A7C0);
        return;
    }
    ui_fill(0.0f, 0.0f, 1280.0f, 720.0f, 0.0f, 0xFF090B10);
    /* Soft coloured light, like iOS's: big discs whose edges fade out over most of their radius. */
    ui_soft(-360.0f, -420.0f, 1040.0f, 1040.0f, 520.0f, 700.0f, 0xB0206AA8);
    ui_soft(600.0f, 120.0f, 1040.0f, 1040.0f, 520.0f, 700.0f, 0x90503C78);
    ui_soft(780.0f, -180.0f, 840.0f, 840.0f, 420.0f, 560.0f, 0x70805A2A);
    ui_soft(180.0f, 400.0f, 760.0f, 760.0f, 380.0f, 520.0f, 0x60205A66);
}

void ui_poster(float alpha)
{
    if (!ui.open)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, alpha };
    const float x = (1280.0f - (float)POSTER_WIDTH) * 0.5f;
    const float y = (720.0f - (float)POSTER_HEIGHT) * 0.5f;
    use_texture(TEXTURE_POSTER);
    put_quad(x, y, x + (float)POSTER_WIDTH, y + (float)POSTER_HEIGHT, color, 0.0f, 0.0f, 1.0f, 1.0f,
        x + (float)POSTER_WIDTH * 0.5f, y + (float)POSTER_HEIGHT * 0.5f, 2000.0f, 2000.0f, 0.0f, 0.0f, 1.0f, 2.0f);
}

int ui_cover_count(void) { return COVER_COUNT; }
const char *ui_cover_name(int i) { return (i >= 0 && i < COVER_COUNT) ? cover_names[i] : ""; }
int ui_button_count(void) { return BUTTON_COUNT; }

/* A picture as a rounded square: the same shader as the poster, with its corners rounded by the radius. */
void ui_cover(int index, float x, float y, float size, float radius, float alpha)
{
    if (!ui.open || index < 0 || index >= COVER_COUNT)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, alpha };
    use_texture(TEXTURE_COVER0 + index);
    put_quad(x, y, x + size, y + size, color, 0.0f, 0.0f, 1.0f, 1.0f, x + size * 0.5f, y + size * 0.5f,
        size * 0.5f, size * 0.5f, radius, 0.0f, 1.0f, 2.0f);
}

void ui_button(int index, float x, float y, float size, float alpha)
{
    if (!ui.open || index < 0 || index >= BUTTON_COUNT)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, alpha };
    use_texture(TEXTURE_BUTTON0 + index);
    put_quad(x, y, x + size, y + size, color, 0.0f, 0.0f, 1.0f, 1.0f, x + size * 0.5f, y + size * 0.5f,
        size * 0.5f, size * 0.5f, 0.0f, 0.0f, 1.0f, 3.0f);      /* mode 3: the picture's own alpha */
}

void ui_background_clear(void)
{
    for (int i = 0; i < ui.bg_count; i++)
        xsdk_texture_free(&ui.bg[i]);
    ui.bg_count = 0;
    ui.bg_cur = 0;
    ui.bg_acc = 0;
}

bool ui_has_background(void)
{
    return ui.bg_count > 0;
}

/* Frames of a picture (each width x height RGB565), with how long each stays in ms (one frame: any value). */
bool ui_background_frames(const uint16_t *const *pixels, const uint32_t *delays, int count, uint32_t width, uint32_t height)
{
    if (!ui.open || !pixels || count < 1 || count > BG_MAX || !width || !height)
        return false;
    ui_background_clear();
    for (int i = 0; i < count; i++) {
        NTSTATUS st = xsdk_texture_create(&ui.bg[i], XSDK_FORMAT_R5G6B5, width, height, 1, true);
        if (!NT_SUCCESS(st)) {
            xsdk_log_write("ui: background frame %d failed: 0x%08X", i, (unsigned)st);
            ui_background_clear();
            return false;
        }
        xsdk_texture_upload(&ui.bg[i], 0, pixels[i], width * 2);
        xsdk_gpu_invalidate(ui.bg[i].address, ui.bg[i].size_bytes);
        ui.bg_delay[i] = delays ? (delays[i] ? delays[i] : 100) : 0;
        ui.bg_count = i + 1;
    }
    ui.bg_cur = 0;
    ui.bg_acc = 0;
    return true;
}

bool ui_background_set(const uint16_t *pixels, uint32_t width, uint32_t height)
{
    const uint16_t *one[1] = { pixels };
    return ui_background_frames(one, NULL, 1, width, height);
}

int ui_background_frame_index(void) { return ui.bg_cur; }

/* Moves an animated background on by the time passed, in milliseconds. */
void ui_background_tick(uint32_t ms)
{
    if (ui.bg_count < 2)
        return;
    ui.bg_acc += ms;
    while (ui.bg_acc >= ui.bg_delay[ui.bg_cur]) {
        ui.bg_acc -= ui.bg_delay[ui.bg_cur];
        ui.bg_cur = (ui.bg_cur + 1) % ui.bg_count;
        if (ui.bg_delay[ui.bg_cur] == 0)
            break;
    }
}

/* The picture over the whole screen. Drawn first, so everything else lies over it. */
void ui_background(void)
{
    if (!ui.open || ui.bg_count == 0)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    use_texture(TEXTURE_BACKGROUND);
    put_quad(0.0f, 0.0f, 1280.0f, 720.0f, color, 0.0f, 0.0f, 1.0f, 1.0f, 640.0f, 360.0f, 640.0f, 360.0f, 0.0f, 0.0f, 1.0f, 2.0f);
}

/* ------------------------------------------------------------ text in the chosen font */

typedef struct { const FontGlyph *glyphs; int count; int line; int tex; } FontRef;

static const FontRef font_table[3] = {
    { font_sans_glyphs, sizeof font_sans_glyphs / sizeof font_sans_glyphs[0], FONT_SANS_LINE, 0 },
    { font_mono_glyphs, sizeof font_mono_glyphs / sizeof font_mono_glyphs[0], FONT_MONO_LINE, 1 },
    { font_serif_glyphs, sizeof font_serif_glyphs / sizeof font_serif_glyphs[0], FONT_SERIF_LINE, 2 },
};
static const int font_atlas_w[3] = { FONT_SANS_W, FONT_MONO_W, FONT_SERIF_W };
static const int font_atlas_h[3] = { FONT_SANS_H_PX, FONT_MONO_H_PX, FONT_SERIF_H_PX };

static const FontGlyph *find_glyph(const FontRef *f, uint32_t cp)
{
    for (int i = 0; i < f->count; i++)
        if (f->glyphs[i].cp == cp)
            return &f->glyphs[i];
    return NULL;
}

/* UTF-8 to code points for the Latin-1 range; anything else is skipped. */
static uint32_t next_cp(const char **p)
{
    const unsigned char *s = (const unsigned char *)*p;
    if (!s[0]) return 0;
    if (s[0] < 0x80) { *p += 1; return s[0]; }
    if ((s[0] & 0xE0) == 0xC0 && s[1]) { *p += 2; return ((s[0] & 0x1F) << 6) | (s[1] & 0x3F); }
    *p += 1;
    return 0xFFFF;
}

int ui_font_count(void) { return 3; }

int ui_text_width(int font, const char *utf8)
{
    if (font < 0 || font >= 3) return 0;
    int w = 0;
    const char *p = utf8;
    for (uint32_t cp = next_cp(&p); cp; cp = next_cp(&p)) {
        const FontGlyph *g = find_glyph(&font_table[font], cp);
        if (g) w += g->adv;
    }
    return w;
}

/* Draws utf8 with the font, its top-left at x,y. Flushes at once, so the order with other drawing is kept. */
void ui_text(int font, float x, float y, uint32_t argb, const char *utf8)
{
    if (!ui.open || font < 0 || font >= 3)
        return;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    const FontRef *f = &font_table[font];
    const float aw = (float)font_atlas_w[font], ah = (float)font_atlas_h[font];
    use_texture(TEXTURE_FONT0 + font);
    const char *p = utf8;
    float pen = x;
    for (uint32_t cp = next_cp(&p); cp; cp = next_cp(&p)) {
        const FontGlyph *g = find_glyph(f, cp);
        if (!g) { if (cp != 0xFFFF) pen += 0; continue; }
        if (g->w && g->h) {
            const float x0 = pen + g->bx, y0 = y + g->by;
            const float x1 = x0 + g->w, y1 = y0 + g->h;
            put_quad(x0, y0, x1, y1, color, g->x / aw, g->y / ah, (g->x + g->w) / aw, (g->y + g->h) / ah,
                (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, g->w * 0.5f, g->h * 0.5f, 0.0f, 0.0f, 1.0f, 1.0f);
        }
        pen += g->adv;
    }
    ui_flush();
}

/* ------------------------------------------------------------ the font from the drive (userfont) */

bool ui_user_font_set(const UserFontAtlas *a)
{
    if (!ui.open || !a || !a->pix) return false;
    ui_user_font_clear();
    NTSTATUS st = xsdk_texture_create(&ui.userfont, XSDK_FORMAT_R8, (uint32_t)a->aw, (uint32_t)a->ah, 1, true);
    if (!NT_SUCCESS(st)) return false;
    xsdk_texture_upload(&ui.userfont, 0, a->pix, (uint32_t)a->aw);
    xsdk_gpu_invalidate(ui.userfont.address, ui.userfont.size_bytes);
    memcpy(ui.uglyph, a->g, sizeof ui.uglyph);
    ui.uascent = a->ascent;
    ui.uw = a->aw;
    ui.uh = a->ah;
    ui.has_userfont = true;
    return true;
}

void ui_user_font_clear(void)
{
    if (ui.has_userfont) xsdk_texture_free(&ui.userfont);
    ui.has_userfont = false;
}

bool ui_user_font_ready(void) { return ui.has_userfont; }

int ui_user_text_width(const char *utf8)
{
    if (!ui.has_userfont || !utf8) return 0;
    float w = 0;
    const char *p = utf8;
    for (uint32_t cp = next_cp(&p); cp; cp = next_cp(&p))
        if (cp < 256) w += ui.uglyph[cp].adv;
    return (int)(w + 0.5f);
}

void ui_user_text(float x, float y, uint32_t argb, const char *utf8)
{
    if (!ui.open || !ui.has_userfont || !utf8)
        return;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    const float aw = (float)ui.uw, ah = (float)ui.uh;
    use_texture(TEXTURE_USERFONT);
    const char *p = utf8;
    float pen = x;
    for (uint32_t cp = next_cp(&p); cp; cp = next_cp(&p)) {
        if (cp >= 256) continue;
        const UserGlyph *g = &ui.uglyph[cp];
        if (g->w && g->h) {
            const float x0 = pen + g->bx, y0 = y + g->by;
            const float x1 = x0 + g->w, y1 = y0 + g->h;
            put_quad(x0, y0, x1, y1, color, g->x / aw, g->y / ah, (g->x + g->w) / aw, (g->y + g->h) / ah,
                (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, g->w * 0.5f, g->h * 0.5f, 0.0f, 0.0f, 1.0f, 1.0f);
        }
        pen += g->adv;
    }
    ui_flush();
}

/* A flag (0 Tunisia, 1 Algeria, 2 United Kingdom, 3 France, 4 Spain), at x,y, drawn at its own size. */
void ui_flag(int index, float x, float y, float w, float h)
{
    if (!ui.open || index < 0 || index >= FLAG_COUNT)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    use_texture(TEXTURE_FLAG0 + index);
    put_quad(x, y, x + w, y + h, color, 0.0f, 0.0f, 1.0f, 1.0f, x + w * 0.5f, y + h * 0.5f, w * 0.5f, h * 0.5f,
        2.0f, 0.0f, 1.0f, 2.0f);
}

/* ------------------------------------------------------------ Arabic text (pictures) */

/* The index of an Arabic string in the table, or -1 if it is not there. */
int ui_arabic_find(const char *s)
{
    for (int i = 0; i < AR_COUNT; i++)
        if (!strcmp(arabic_entries[i].text, s))
            return i;
    return -1;
}

int ui_arabic_width(int index)
{
    return (index >= 0 && index < AR_COUNT) ? arabic_entries[index].w - 4 : 0;
}

/* Draws the Arabic string at x,y (its top-left, like the other text). Flushes at once. */
void ui_arabic(int index, float x, float y, uint32_t argb)
{
    if (!ui.open || index < 0 || index >= AR_COUNT)
        return;
    const ArabicEntry *e = &arabic_entries[index];
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    const float aw = (float)AR_ATLAS_W, ah = (float)AR_ATLAS_H;
    const float x0 = x + e->left - 2.0f, y0 = y + e->top - 2.0f, x1 = x0 + e->w, y1 = y0 + e->h;
    use_texture(TEXTURE_ARABIC);
    put_quad(x0, y0, x1, y1, color, e->x / aw, e->y / ah, (e->x + e->w) / aw, (e->y + e->h) / ah,
        (x0 + x1) * 0.5f, (y0 + y1) * 0.5f, e->w * 0.5f, e->h * 0.5f, 0.0f, 0.0f, 1.0f, 1.0f);
    ui_flush();
}

/* A button or picture drawn tinted by colour: the picture's own colours times the colour (white = as it is). */
void ui_button_tint(int index, float x, float y, float size, uint32_t argb)
{
    if (!ui.open || index < 0 || index >= BUTTON_COUNT)
        return;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    use_texture(TEXTURE_BUTTON0 + index);
    put_quad(x, y, x + size, y + size, color, 0.0f, 0.0f, 1.0f, 1.0f, x + size * 0.5f, y + size * 0.5f,
        size * 0.5f, size * 0.5f, 0.0f, 0.0f, 1.0f, 3.0f);
}

/* The folder icon the user made from a picture: 64x64 RGBA with its background cut out. */
bool ui_custom_icon_set(const uint8_t *rgba64)
{
    if (!ui.open || !rgba64)
        return false;
    if (ui.has_custom_icon) {
        xsdk_texture_free(&ui.custom_icon);
        ui.has_custom_icon = false;
    }
    NTSTATUS st = xsdk_texture_create(&ui.custom_icon, XSDK_FORMAT_R8G8B8A8, 64, 64, 1, true);
    if (!NT_SUCCESS(st))
        return false;
    xsdk_texture_upload(&ui.custom_icon, 0, rgba64, 64 * 4);
    xsdk_gpu_invalidate(ui.custom_icon.address, ui.custom_icon.size_bytes);
    ui.has_custom_icon = true;
    return true;
}

bool ui_has_custom_icon(void)
{
    return ui.has_custom_icon;
}

/* Draws the custom icon tinted by argb (white = its own colours). */
void ui_custom_icon(float x, float y, float size, uint32_t argb)
{
    if (!ui.open || !ui.has_custom_icon)
        return;
    const float color[4] = { channel(argb >> 16), channel(argb >> 8), channel(argb), channel(argb >> 24) };
    use_texture(TEXTURE_CUSTOM);
    put_quad(x, y, x + size, y + size, color, 0.0f, 0.0f, 1.0f, 1.0f, x + size * 0.5f, y + size * 0.5f,
        size * 0.5f, size * 0.5f, 0.0f, 0.0f, 1.0f, 3.0f);
}
