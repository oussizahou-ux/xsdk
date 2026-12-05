#include "png.h"

#include <stdlib.h>
#include <string.h>

/* ------------------------------------------------------------ inflate (RFC 1951), memory to memory */

typedef struct {
    const uint8_t *in;
    size_t in_size, in_pos;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *out;
    size_t out_size, out_pos;
    int err;
} Inf;

static int bits(Inf *s, int n)
{
    uint32_t v = s->bitbuf;
    while (s->bitcnt < n) {
        if (s->in_pos >= s->in_size) { s->err = PNG_ERR_DATA; return 0; }
        v |= (uint32_t)s->in[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    s->bitbuf = v >> n;
    s->bitcnt -= n;
    return (int)(v & ((1u << n) - 1));
}

typedef struct { short count[16]; short symbol[320]; } Huff;

static int build(Huff *h, const short *len, int n)
{
    for (int i = 0; i < 16; i++) h->count[i] = 0;
    for (int i = 0; i < n; i++) h->count[len[i]]++;
    if (h->count[0] == n) return 0;
    short offs[16];
    offs[1] = 0;
    for (int i = 1; i < 15; i++) offs[i + 1] = offs[i] + h->count[i];
    for (int i = 0; i < n; i++) if (len[i]) h->symbol[offs[len[i]]++] = (short)i;
    return 0;
}

static int decode_sym(Inf *s, const Huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len < 16; len++) {
        code |= bits(s, 1);
        if (s->err) return -1;
        int count = h->count[len];
        if (code - count < first) return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    s->err = PNG_ERR_DATA;
    return -1;
}

static const short LBASE[29] = {3,4,5,6,7,8,9,10,11,13,15,17,19,23,27,31,35,43,51,59,67,83,99,115,131,163,195,227,258};
static const short LEXT[29] = {0,0,0,0,0,0,0,0,1,1,1,1,2,2,2,2,3,3,3,3,4,4,4,4,5,5,5,5,0};
static const short DBASE[30] = {1,2,3,4,5,7,9,13,17,25,33,49,65,97,129,193,257,385,513,769,1025,1537,2049,3073,4097,6145,8193,12289,16385,24577};
static const short DEXT[30] = {0,0,0,0,1,1,2,2,3,3,4,4,5,5,6,6,7,7,8,8,9,9,10,10,11,11,12,12,13,13};

static int codes(Inf *s, const Huff *lc, const Huff *dc)
{
    for (;;) {
        int sym = decode_sym(s, lc);
        if (s->err) return s->err;
        if (sym < 256) {
            if (s->out_pos >= s->out_size) return PNG_ERR_DATA;
            s->out[s->out_pos++] = (uint8_t)sym;
        } else if (sym == 256) {
            return PNG_OK;
        } else {
            sym -= 257;
            if (sym >= 29) return PNG_ERR_DATA;
            int len = LBASE[sym] + bits(s, LEXT[sym]);
            int ds = decode_sym(s, dc);
            if (s->err || ds >= 30) return PNG_ERR_DATA;
            size_t dist = DBASE[ds] + bits(s, DEXT[ds]);
            if (s->err) return s->err;
            if (dist > s->out_pos || s->out_pos + (size_t)len > s->out_size) return PNG_ERR_DATA;
            for (int i = 0; i < len; i++, s->out_pos++)
                s->out[s->out_pos] = s->out[s->out_pos - dist];
        }
    }
}

static int inflate(const uint8_t *in, size_t in_size, uint8_t *out, size_t out_size)
{
    Inf s = { in, in_size, 0, 0, 0, out, out_size, 0, 0 };
    int last;
    do {
        last = bits(&s, 1);
        int type = bits(&s, 2);
        if (s.err) return s.err;
        if (type == 0) {
            s.bitbuf = 0; s.bitcnt = 0;
            if (s.in_pos + 4 > s.in_size) return PNG_ERR_DATA;
            size_t len = s.in[s.in_pos] | (s.in[s.in_pos + 1] << 8);
            s.in_pos += 4;
            if (s.in_pos + len > s.in_size || s.out_pos + len > s.out_size) return PNG_ERR_DATA;
            memcpy(out + s.out_pos, s.in + s.in_pos, len);
            s.in_pos += len;
            s.out_pos += len;
        } else if (type == 1) {
            short l[320]; Huff lc, dc; int i;
            for (i = 0; i < 144; i++) l[i] = 8;
            for (; i < 256; i++) l[i] = 9;
            for (; i < 280; i++) l[i] = 7;
            for (; i < 288; i++) l[i] = 8;
            build(&lc, l, 288);
            for (i = 0; i < 30; i++) l[i] = 5;
            build(&dc, l, 30);
            int rc = codes(&s, &lc, &dc);
            if (rc) return rc;
        } else if (type == 2) {
            static const short order[19] = {16,17,18,0,8,7,9,6,10,5,11,4,12,3,13,2,14,1,15};
            short l[320] = {0};
            Huff lc, dc, cl;
            int nlen = bits(&s, 5) + 257, ndist = bits(&s, 5) + 1, ncode = bits(&s, 4) + 4;
            if (s.err) return s.err;
            for (int i = 0; i < ncode; i++) l[order[i]] = (short)bits(&s, 3);
            build(&cl, l, 19);
            int idx = 0;
            short ll[320] = {0};
            while (idx < nlen + ndist) {
                int sym = decode_sym(&s, &cl);
                if (s.err) return s.err;
                if (sym < 16) { ll[idx++] = (short)sym; continue; }
                int rep = 0; short val = 0;
                if (sym == 16) { if (!idx) return PNG_ERR_DATA; val = ll[idx - 1]; rep = 3 + bits(&s, 2); }
                else if (sym == 17) rep = 3 + bits(&s, 3);
                else rep = 11 + bits(&s, 7);
                if (s.err || idx + rep > nlen + ndist) return PNG_ERR_DATA;
                while (rep--) ll[idx++] = val;
            }
            build(&lc, ll, nlen);
            build(&dc, ll + nlen, ndist);
            int rc = codes(&s, &lc, &dc);
            if (rc) return rc;
        } else {
            return PNG_ERR_DATA;
        }
    } while (!last);
    return PNG_OK;
}

/* ------------------------------------------------------------ PNG */

static uint32_t be32(const uint8_t *p) { return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3]; }

static int paeth(int a, int b, int c)
{
    int p = a + b - c, pa = p > a ? p - a : a - p, pb = p > b ? p - b : b - p, pc = p > c ? p - c : c - p;
    if (pa <= pb && pa <= pc) return a;
    if (pb <= pc) return b;
    return c;
}

int png_decode(const uint8_t *data, size_t size, uint8_t **out, uint32_t *width, uint32_t *height)
{
    static const uint8_t sig[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    if (size < 8 || memcmp(data, sig, 8)) return PNG_ERR_FORMAT;
    size_t p = 8;
    uint32_t w = 0, h = 0;
    int depth = 0, ctype = -1, interlace = 0;
    uint8_t *idat = NULL;
    size_t idat_len = 0;
    uint8_t pal[256][4];
    int npal = 0;
    for (int i = 0; i < 256; i++) pal[i][0] = pal[i][1] = pal[i][2] = 0, pal[i][3] = 255;
    while (p + 8 <= size) {
        uint32_t len = be32(data + p);
        const uint8_t *type = data + p + 4;
        const uint8_t *body = data + p + 8;
        if (p + 12 + len > size) { free(idat); return PNG_ERR_FORMAT; }
        if (!memcmp(type, "IHDR", 4)) {
            w = be32(body); h = be32(body + 4);
            depth = body[8]; ctype = body[9]; interlace = body[12];
        } else if (!memcmp(type, "PLTE", 4)) {
            npal = (int)(len / 3);
            for (int i = 0; i < npal && i < 256; i++) { pal[i][0] = body[3*i]; pal[i][1] = body[3*i+1]; pal[i][2] = body[3*i+2]; }
        } else if (!memcmp(type, "tRNS", 4) && ctype == 3) {
            for (uint32_t i = 0; i < len && i < 256; i++) pal[i][3] = body[i];
        } else if (!memcmp(type, "IDAT", 4)) {
            uint8_t *n = (uint8_t *)realloc(idat, idat_len + len);
            if (!n) { free(idat); return PNG_ERR_NOMEM; }
            memcpy(n + idat_len, body, len);
            idat = n; idat_len += len;
        } else if (!memcmp(type, "IEND", 4)) {
            break;
        }
        p += 12 + len;
    }
    if (!w || !h || !idat || depth != 8 || interlace != 0) { free(idat); return PNG_ERR_UNSUPPORTED; }
    int chans = ctype == 0 ? 1 : ctype == 2 ? 3 : ctype == 3 ? 1 : ctype == 4 ? 2 : ctype == 6 ? 4 : 0;
    if (!chans) { free(idat); return PNG_ERR_UNSUPPORTED; }
    size_t stride = (size_t)w * chans;
    size_t raw_size = (stride + 1) * h;
    uint8_t *raw = (uint8_t *)malloc(raw_size);
    if (!raw) { free(idat); return PNG_ERR_NOMEM; }
    if (idat_len < 2) { free(idat); free(raw); return PNG_ERR_DATA; }
    int rc = inflate(idat + 2, idat_len - 2, raw, raw_size);     /* skip the zlib header */
    free(idat);
    if (rc) { free(raw); return rc; }
    /* undo the filters, in place, row by row */
    uint8_t *prev = (uint8_t *)calloc(stride, 1);
    uint8_t *img = (uint8_t *)malloc((size_t)w * h * chans);
    if (!prev || !img) { free(raw); free(prev); free(img); return PNG_ERR_NOMEM; }
    int bpp = chans;
    for (uint32_t y = 0; y < h; y++) {
        uint8_t f = raw[y * (stride + 1)];
        uint8_t *line = raw + y * (stride + 1) + 1;
        uint8_t *dst = img + (size_t)y * stride;
        for (size_t x = 0; x < stride; x++) {
            int a = x >= (size_t)bpp ? dst[x - bpp] : 0;
            int b = prev[x];
            int c = x >= (size_t)bpp ? prev[x - bpp] : 0;
            int v = line[x];
            switch (f) {
            case 0: break;
            case 1: v += a; break;
            case 2: v += b; break;
            case 3: v += (a + b) / 2; break;
            case 4: v += paeth(a, b, c); break;
            default: free(raw); free(prev); free(img); return PNG_ERR_DATA;
            }
            dst[x] = (uint8_t)v;
        }
        memcpy(prev, dst, stride);
    }
    free(raw);
    free(prev);
    /* to RGBA */
    uint8_t *rgba = (uint8_t *)malloc((size_t)w * h * 4);
    if (!rgba) { free(img); return PNG_ERR_NOMEM; }
    for (size_t i = 0; i < (size_t)w * h; i++) {
        const uint8_t *s = img + i * chans;
        uint8_t *d = rgba + i * 4;
        switch (ctype) {
        case 0: d[0] = d[1] = d[2] = s[0]; d[3] = 255; break;
        case 4: d[0] = d[1] = d[2] = s[0]; d[3] = s[1]; break;
        case 2: d[0] = s[0]; d[1] = s[1]; d[2] = s[2]; d[3] = 255; break;
        case 6: memcpy(d, s, 4); break;
        case 3: { int k = s[0]; memcpy(d, pal[k], 4); break; }
        }
    }
    free(img);
    *out = rgba;
    *width = w;
    *height = h;
    (void)npal;
    return PNG_OK;
}
