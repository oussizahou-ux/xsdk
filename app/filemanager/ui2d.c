/* ui2d: see ui2d.h. It follows xsdk's own text drawing (src/text.c): a ring of vertex memory in blocks, each block
 * reused once the GPU has passed the fence queued when the block was left, quads drawn with one indexed draw. */
#include "ui2d.h"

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
#include "covers_data.h"
#include "icons_data.h"
#include "poster_data.h"

enum {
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
    TEXTURE_BACKGROUND = TEXTURE_BUTTON0 + 10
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
    XsdkTexture background;
    bool has_background;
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

    for (int i = 0; i < COVER_COUNT; i++) {
        st = xsdk_texture_create(&ui.covers[i], XSDK_FORMAT_DXT1, COVER_SIDE, COVER_SIDE, 1, true);
        if (!NT_SUCCESS(st))
            return st;
        xsdk_texture_upload(&ui.covers[i], 0, cover_data[i], (COVER_SIDE / 4) * 8);
        xsdk_gpu_invalidate(ui.covers[i].address, ui.covers[i].size_bytes);
    }
    for (int i = 0; i < BUTTON_COUNT; i++) {
        st = xsdk_texture_create(&ui.buttons[i], XSDK_FORMAT_DXT1, BUTTON_SIDE, BUTTON_SIDE, 1, true);
        if (!NT_SUCCESS(st))
            return st;
        xsdk_texture_upload(&ui.buttons[i], 0, button_data[i], (BUTTON_SIDE / 4) * 8);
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
    if (ui.ring)
        xsdk_gpu_free(ui.ring);
    if (ui.has_background)
        xsdk_texture_free(&ui.background);
    xsdk_shader_free(&ui.pixel);
    xsdk_shader_free(&ui.vertex);
    for (int i = 0; i < COVER_COUNT; i++)
        xsdk_texture_free(&ui.covers[i]);
    for (int i = 0; i < BUTTON_COUNT; i++)
        xsdk_texture_free(&ui.buttons[i]);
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
    if (which == TEXTURE_BACKGROUND) return &ui.background;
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

void ui_wallpaper(void)
{
    if (!ui.open)
        return;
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
        size * 0.5f, size * 0.5f, 0.0f, 0.0f, 1.0f, 2.0f);
}

bool ui_background_set(const uint16_t *pixels, uint32_t width, uint32_t height)
{
    if (!ui.open || !pixels || !width || !height)
        return false;
    if (ui.has_background) {
        ui_background_clear();
    }
    NTSTATUS st = xsdk_texture_create(&ui.background, XSDK_FORMAT_R5G6B5, width, height, 1, true);
    if (!NT_SUCCESS(st)) {
        xsdk_log_write("ui: background texture failed: 0x%08X", (unsigned)st);
        return false;
    }
    xsdk_texture_upload(&ui.background, 0, pixels, width * 2);
    xsdk_gpu_invalidate(ui.background.address, ui.background.size_bytes);
    ui.has_background = true;
    return true;
}

void ui_background_clear(void)
{
    if (ui.has_background) {
        xsdk_texture_free(&ui.background);
        ui.has_background = false;
    }
}

bool ui_has_background(void)
{
    return ui.has_background;
}

/* The picture over the whole screen. Drawn first, so everything else lies over it. */
void ui_background(void)
{
    if (!ui.open || !ui.has_background)
        return;
    const float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
    use_texture(TEXTURE_BACKGROUND);
    put_quad(0.0f, 0.0f, 1280.0f, 720.0f, color, 0.0f, 0.0f, 1.0f, 1.0f, 640.0f, 360.0f, 640.0f, 360.0f, 0.0f, 0.0f, 1.0f, 2.0f);
}
