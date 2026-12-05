#include "gif.h"

#include <stdlib.h>
#include <string.h>

typedef struct { const uint8_t *d; size_t n, p; } Rd;

static int u8(Rd *r, uint8_t *v) { if (r->p >= r->n) return -1; *v = r->d[r->p++]; return 0; }
static int u16(Rd *r, uint16_t *v) { uint8_t a, b; if (u8(r, &a) || u8(r, &b)) return -1; *v = (uint16_t)(a | (b << 8)); return 0; }

/* Reads data sub-blocks into one buffer. */
static int read_blocks(Rd *r, uint8_t **buf, size_t *len)
{
    *buf = NULL; *len = 0;
    for (;;) {
        uint8_t n;
        if (u8(r, &n)) return -1;
        if (!n) return 0;
        if (r->p + n > r->n) return -1;
        uint8_t *nb = (uint8_t *)realloc(*buf, *len + n);
        if (!nb) return -2;
        memcpy(nb + *len, r->d + r->p, n);
        *buf = nb; *len += n; r->p += n;
    }
}

/* LZW, GIF flavour: codes of growing width, clear and end codes, dictionary of prefix/suffix. */
static int lzw(const uint8_t *src, size_t srclen, int min_code, uint8_t *dst, size_t dstlen)
{
    enum { MAXC = 4096 };
    uint16_t prefix[MAXC];
    uint8_t suffix[MAXC], stack[MAXC];
    int clear = 1 << min_code, eoi = clear + 1, next = eoi + 1, size = min_code + 1;
    int prev = -1;
    uint8_t first = 0;
    size_t bitpos = 0, outp = 0;
    for (int i = 0; i < clear; i++) { prefix[i] = 0xFFFF; suffix[i] = (uint8_t)i; }
    for (;;) {
        if (bitpos + (size_t)size > srclen * 8) break;
        int code = 0;
        for (int b = 0; b < size; b++, bitpos++)
            code |= ((src[bitpos >> 3] >> (bitpos & 7)) & 1) << b;
        if (code == clear) { size = min_code + 1; next = eoi + 1; prev = -1; continue; }
        if (code == eoi) break;
        int sp = 0, c;
        if (code < next) {
            c = code;
        } else if (code == next && prev >= 0) {
            c = prev;
            stack[sp++] = first;   /* the KwKwK case: the new entry is the previous string plus its first byte */
        } else {
            return -1;
        }
        while (c != 0xFFFF && sp < MAXC) {
            stack[sp++] = suffix[c];
            c = prefix[c] == 0xFFFF ? 0xFFFF : prefix[c];
            if (c != 0xFFFF && c >= MAXC) return -1;
            if (c != 0xFFFF && prefix[c] == 0xFFFF && suffix[c] == 0 && 0) break;
        }
        /* stack holds the string in reverse */
        if (sp == 0) return -1;
        first = stack[sp - 1];
        for (int i = sp - 1; i >= 0; i--) {
            if (outp >= dstlen) return 0;
            dst[outp++] = stack[i];
        }
        if (prev >= 0 && next < MAXC) {
            prefix[next] = (uint16_t)prev;
            suffix[next] = first;
            next++;
            if (next == (1 << size) && size < 12) size++;
        }
        prev = code;
    }
    return 0;
}

void gif_free(GifAnim *a)
{
    if (a->frames) { for (uint32_t i = 0; i < a->frame_count; i++) free(a->frames[i]); }
    free(a->frames);
    free(a->delays_ms);
    memset(a, 0, sizeof *a);
}

static int gif_core(const uint8_t *data, size_t size, GifAnim *out, GifFrameFn fn, void *ctx);

int gif_decode(const uint8_t *data, size_t size, GifAnim *out)
{
    return gif_core(data, size, out, NULL, NULL);
}

int gif_stream(const uint8_t *data, size_t size, GifFrameFn fn, void *ctx, uint32_t *width, uint32_t *height)
{
    GifAnim a;
    int rc = gif_core(data, size, &a, fn, ctx);
    if (width) *width = a.width;
    if (height) *height = a.height;
    gif_free(&a);
    return rc;
}

static int gif_core(const uint8_t *data, size_t size, GifAnim *out, GifFrameFn fn, void *ctx)
{
    memset(out, 0, sizeof *out);
    Rd r = { data, size, 0 };
    if (size < 13 || (memcmp(data, "GIF87a", 6) && memcmp(data, "GIF89a", 6))) return GIF_ERR_FORMAT;
    r.p = 6;
    uint16_t sw, sh; uint8_t flags, bg, aspect;
    if (u16(&r, &sw) || u16(&r, &sh) || u8(&r, &flags) || u8(&r, &bg) || u8(&r, &aspect)) return GIF_ERR_FORMAT;
    uint8_t gpal[768] = {0};
    int has_gct = flags & 0x80, gct_size = 2 << (flags & 7);
    if (has_gct) {
        if (r.p + (size_t)gct_size * 3 > size) return GIF_ERR_FORMAT;
        memcpy(gpal, data + r.p, (size_t)gct_size * 3);
        r.p += (size_t)gct_size * 3;
    }
    out->width = sw; out->height = sh;
    size_t pix = (size_t)sw * sh;
    uint8_t *canvas = (uint8_t *)calloc(pix, 4);
    uint8_t *backup = NULL;
    if (!canvas) return GIF_ERR_NOMEM;
    int transparent = -1, disposal = 0, delay = 0, rc = GIF_OK;
    uint8_t *cur_disp = NULL;
    (void)cur_disp;
    while (1) {
        uint8_t intro;
        if (u8(&r, &intro)) break;
        if (intro == 0x3B) break;
        if (intro == 0x21) {
            uint8_t label;
            if (u8(&r, &label)) { rc = GIF_ERR_DATA; break; }
            uint8_t *blk; size_t bl;
            if (label == 0xF9) {                       /* graphic control: disposal, delay, transparency */
                if (read_blocks(&r, &blk, &bl) || bl < 4) { free(blk); rc = GIF_ERR_DATA; break; }
                disposal = (blk[0] >> 2) & 7;
                delay = blk[1] | (blk[2] << 8);
                transparent = (blk[0] & 1) ? blk[3] : -1;
                free(blk);
            } else {
                if (read_blocks(&r, &blk, &bl)) { rc = GIF_ERR_DATA; break; }
                free(blk);
            }
            continue;
        }
        if (intro != 0x2C) { rc = GIF_ERR_DATA; break; }
        uint16_t ix, iy, iw, ih;
        uint8_t iflags;
        if (u16(&r, &ix) || u16(&r, &iy) || u16(&r, &iw) || u16(&r, &ih) || u8(&r, &iflags)) { rc = GIF_ERR_DATA; break; }
        uint8_t lpal[768];
        const uint8_t *pal = gpal;
        int ncol = 2 << (flags & 7);
        if (iflags & 0x80) {
            int lsz = 2 << (iflags & 7);
            if (r.p + (size_t)lsz * 3 > size) { rc = GIF_ERR_DATA; break; }
            memcpy(lpal, data + r.p, (size_t)lsz * 3);
            r.p += (size_t)lsz * 3;
            pal = lpal; ncol = lsz;
        }
        int interlaced = (iflags & 0x40) != 0;
        uint8_t min_code;
        if (u8(&r, &min_code)) { rc = GIF_ERR_DATA; break; }
        uint8_t *lzdata; size_t lzlen;
        if (read_blocks(&r, &lzdata, &lzlen)) { rc = GIF_ERR_DATA; break; }
        size_t npix = (size_t)iw * ih;
        uint8_t *indices = (uint8_t *)malloc(npix ? npix : 1);
        if (!indices) { free(lzdata); rc = GIF_ERR_NOMEM; break; }
        if (lzw(lzdata, lzlen, min_code, indices, npix)) { free(lzdata); free(indices); rc = GIF_ERR_DATA; break; }
        free(lzdata);
        /* where each stored row goes: interlaced images store every 8th, 8th, 4th, 2nd row */
        uint16_t rows[4000];
        int rn = 0;
        if (interlaced) {
            for (int y = 0; y < ih; y += 8) rows[rn++] = (uint16_t)y;
            for (int y = 4; y < ih; y += 8) rows[rn++] = (uint16_t)y;
            for (int y = 2; y < ih; y += 4) rows[rn++] = (uint16_t)y;
            for (int y = 1; y < ih; y += 2) rows[rn++] = (uint16_t)y;
        } else {
            for (int y = 0; y < ih; y++) rows[rn++] = (uint16_t)y;
        }
        if (disposal == 3 || !backup) {                 /* the state before this frame, for "restore to previous" */
            free(backup);
            backup = (uint8_t *)malloc(pix * 4);
            if (backup) memcpy(backup, canvas, pix * 4);
        }
        for (int k = 0; k < rn && k < ih; k++) {
            int y = iy + rows[k];
            if (y >= sh) continue;
            for (int x = 0; x < iw; x++) {
                int px = ix + x;
                if (px >= sw) continue;
                uint8_t idx = indices[(size_t)k * iw + x];
                if (transparent >= 0 && idx == transparent) continue;
                if (idx >= ncol) continue;
                uint8_t *d = canvas + ((size_t)y * sw + px) * 4;
                d[0] = pal[idx * 3]; d[1] = pal[idx * 3 + 1]; d[2] = pal[idx * 3 + 2]; d[3] = 255;
            }
        }
        free(indices);
        /* the frame as it is shown */
        uint8_t *frame = (uint8_t *)malloc(pix * 4);
        if (!frame) { rc = GIF_ERR_NOMEM; break; }
        memcpy(frame, canvas, pix * 4);
        if (fn) {
            const int r = fn(ctx, frame, out->width, out->height, (uint16_t)(delay * 10), out->frame_count);
            free(frame);
            out->frame_count++;
            if (r) { rc = GIF_ERR_DATA; break; }
        } else {
        uint32_t n = out->frame_count;
        uint8_t **nf = (uint8_t **)realloc(out->frames, (n + 1) * sizeof *nf);
        uint16_t *nd = (uint16_t *)realloc(out->delays_ms, (n + 1) * sizeof *nd);
        if (!nf || !nd) { free(frame); rc = GIF_ERR_NOMEM; break; }
        out->frames = nf; out->delays_ms = nd;
        out->frames[n] = frame;
        out->delays_ms[n] = (uint16_t)(delay * 10);
        out->frame_count = n + 1;
        }
        /* what comes next: the disposal of this frame */
        if (disposal == 2) {                            /* restore to background: clear the area */
            for (int y = iy; y < iy + ih && y < sh; y++)
                for (int x = ix; x < ix + iw && x < sw; x++)
                    memset(canvas + ((size_t)y * sw + x) * 4, 0, 4);
        } else if (disposal == 3 && backup) {           /* restore to previous */
            memcpy(canvas, backup, pix * 4);
        }
        delay = 0; transparent = -1; disposal = 0;
    }
    free(backup);
    free(canvas);
    if (rc == GIF_OK && out->frame_count == 0) rc = GIF_ERR_FORMAT;
    if (rc != GIF_OK) gif_free(out);
    return rc;
}
