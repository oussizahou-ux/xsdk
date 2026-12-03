#include "lzma.h"

#include <stdlib.h>
#include <string.h>

static int g_last_error;
int lz_last_error(void) { return g_last_error; }

/* ------------------------------------------------------------ input: bytes from the file, buffered */

enum { IN_BUF = 16384 };

typedef struct {
    lz_read_fn rd;
    void *ctx;
    LzStage *src;           /* when set: read from this stage instead of the file (owned) */
    uint64_t next;          /* next file offset to read */
    uint64_t left;          /* packed bytes not yet fetched from the file */
    uint64_t taken;         /* packed bytes handed to the decoder so far */
    uint8_t *buf;
    uint32_t pos, len;
    int err;
} Input;

static int in_open(Input *in, lz_read_fn rd, void *ctx, uint64_t off, uint64_t size)
{
    memset(in, 0, sizeof *in);
    in->rd = rd;
    in->ctx = ctx;
    in->next = off;
    in->left = size;
    in->buf = (uint8_t *)malloc(IN_BUF);
    return in->buf ? 0 : -1;
}

static void in_close(Input *in) { free(in->buf); in->buf = NULL; }

static int in_refill(Input *in)
{
    if (in->left == 0)
        return 0;
    uint32_t n = in->left < IN_BUF ? (uint32_t)in->left : IN_BUF;
    if (in->src) {
        uint32_t got = 0;
        while (got < n) {
            uint32_t g = 0;
            int r = in->src->read(in->src, in->buf + got, n - got, &g);
            got += g;
            if (r < 0 || (r == LZ_EOF && got < n)) {
                in->err = r < 0 ? r : LZ_ERR_DATA;
                return 0;
            }
        }
    } else if (in->rd(in->ctx, in->next, in->buf, n) != 0) {
        in->err = LZ_ERR_IO;
        return 0;
    }
    in->next += n;
    in->left -= n;
    in->pos = 0;
    in->len = n;
    return 1;
}

static int in_byte(Input *in)           /* -1 at the end or on an error */
{
    if (in->pos >= in->len && !in_refill(in))
        return -1;
    in->taken++;
    return in->buf[in->pos++];
}

static int in_read(Input *in, uint8_t *dst, uint32_t n)       /* all n bytes, or 0 */
{
    while (n) {
        if (in->pos >= in->len && !in_refill(in))
            return 0;
        uint32_t k = in->len - in->pos;
        if (k > n)
            k = n;
        memcpy(dst, in->buf + in->pos, k);
        in->pos += k;
        in->taken += k;
        dst += k;
        n -= k;
    }
    return 1;
}

/* ------------------------------------------------------------ copy */

typedef struct {
    LzStage base;
    Input in;
} CopyStage;

static int copy_read(LzStage *s, uint8_t *buf, uint32_t n, uint32_t *got)
{
    CopyStage *c = (CopyStage *)s;
    *got = 0;
    while (*got < n) {
        if (c->in.pos >= c->in.len && !in_refill(&c->in))
            return c->in.err ? c->in.err : LZ_EOF;
        uint32_t k = c->in.len - c->in.pos;
        if (k > n - *got)
            k = n - *got;
        memcpy(buf + *got, c->in.buf + c->in.pos, k);
        c->in.pos += k;
        *got += k;
    }
    return LZ_OK;
}

static void copy_destroy(LzStage *s)
{
    CopyStage *c = (CopyStage *)s;
    in_close(&c->in);
    free(c);
}

LzStage *lz_copy_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size)
{
    CopyStage *c = (CopyStage *)calloc(1, sizeof *c);
    if (!c) { g_last_error = LZ_ERR_NOMEM; return NULL; }
    if (in_open(&c->in, rd, ctx, offset, packed_size) != 0) { free(c); g_last_error = LZ_ERR_NOMEM; return NULL; }
    c->base.read = copy_read;
    c->base.destroy = copy_destroy;
    return &c->base;
}

/* ------------------------------------------------------------ LZMA core */

enum {
    kNumPosBitsMax = 4, kNumStates = 12, kLenLowBits = 3, kLenMidBits = 3, kLenHighBits = 8,
    kNumLenToPosStates = 4, kNumAlignBits = 4, kEndPosModelIndex = 14, kNumFullDistances = 1 << 7,
    kMatchMinLen = 2, kTop = 1u << 24
};

typedef struct {
    uint16_t choice, choice2;
    uint16_t low[1 << kNumPosBitsMax][1 << kLenLowBits];
    uint16_t mid[1 << kNumPosBitsMax][1 << kLenMidBits];
    uint16_t high[1 << kLenHighBits];
} LenCoder;

typedef struct {
    uint16_t is_match[kNumStates][1 << kNumPosBitsMax];
    uint16_t is_rep[kNumStates], is_rep_g0[kNumStates], is_rep_g1[kNumStates], is_rep_g2[kNumStates];
    uint16_t is_rep0_long[kNumStates][1 << kNumPosBitsMax];
    uint16_t pos_slot[kNumLenToPosStates][1 << 6];
    uint16_t pos_special[kNumFullDistances - kEndPosModelIndex + 1];
    uint16_t align[1 << kNumAlignBits];
    LenCoder len, rep_len;
} LzmaProbs;

typedef struct {
    Input *in;                    /* where the range coder reads from */
    uint32_t range, code;
    int lc, lp, pb;
    uint16_t *literal;            /* 0x300 << (lc + lp) probabilities */
    size_t literal_count;
    LzmaProbs p;
    uint32_t state, rep0, rep1, rep2, rep3;
    uint8_t *dict;
    uint32_t dsize, dpos;         /* the circular dictionary and where the next byte goes */
    uint32_t proc_pos;            /* bytes since the last dictionary reset (positions in the model) */
    uint32_t dvalid;              /* how many bytes of the dictionary hold data, up to dsize */
    uint32_t rem_len;             /* match bytes still to copy */
    int err;
} Lzma;

static void rc_init_probs(uint16_t *p, size_t n) { for (size_t i = 0; i < n; i++) p[i] = 1024; }

static void lzma_reset_state(Lzma *d)
{
    rc_init_probs((uint16_t *)&d->p, sizeof d->p / sizeof(uint16_t));
    rc_init_probs(d->literal, d->literal_count);
    d->state = 0;
    d->rep0 = d->rep1 = d->rep2 = d->rep3 = 0;
    d->rem_len = 0;
}

static int rc_start(Lzma *d)           /* five bytes: a zero, then the code */
{
    int b = in_byte(d->in);
    if (b != 0)
        return 0;
    d->code = 0;
    for (int i = 0; i < 4; i++) {
        b = in_byte(d->in);
        if (b < 0)
            return 0;
        d->code = (d->code << 8) | (uint32_t)b;
    }
    d->range = 0xFFFFFFFFu;
    return 1;
}

static inline void rc_norm(Lzma *d)
{
    if (d->range < kTop) {
        int b = in_byte(d->in);
        if (b < 0) {
            d->err = d->in->err ? d->in->err : LZ_ERR_DATA;
            b = 0;
        }
        d->range <<= 8;
        d->code = (d->code << 8) | (uint32_t)b;
    }
}

static inline uint32_t rc_bit(Lzma *d, uint16_t *p)
{
    rc_norm(d);
    uint32_t bound = (d->range >> 11) * *p;
    if (d->code < bound) {
        d->range = bound;
        *p = (uint16_t)(*p + ((2048 - *p) >> 5));
        return 0;
    }
    d->range -= bound;
    d->code -= bound;
    *p = (uint16_t)(*p - (*p >> 5));
    return 1;
}

static uint32_t rc_tree(Lzma *d, uint16_t *probs, int bits)
{
    uint32_t m = 1;
    for (int i = 0; i < bits; i++)
        m = (m << 1) | rc_bit(d, &probs[m]);
    return m - (1u << bits);
}

static uint32_t rc_tree_reverse(Lzma *d, uint16_t *probs, int bits)
{
    uint32_t m = 1, sym = 0;
    for (int i = 0; i < bits; i++) {
        uint32_t b = rc_bit(d, &probs[m]);
        m = (m << 1) | b;
        sym |= b << i;
    }
    return sym;
}

static uint32_t rc_direct(Lzma *d, int bits)
{
    uint32_t r = 0;
    while (bits--) {
        rc_norm(d);
        d->range >>= 1;
        uint32_t b = 0;
        if (d->code >= d->range) {
            d->code -= d->range;
            b = 1;
        }
        r = (r << 1) | b;
    }
    return r;
}

static uint32_t len_decode(Lzma *d, LenCoder *lc, uint32_t pos_state)
{
    if (!rc_bit(d, &lc->choice))
        return rc_tree(d, lc->low[pos_state], kLenLowBits);
    if (!rc_bit(d, &lc->choice2))
        return 8 + rc_tree(d, lc->mid[pos_state], kLenMidBits);
    return 16 + rc_tree(d, lc->high, kLenHighBits);
}

static int lzma_set_props(Lzma *d, int lc, int lp, int pb)
{
    size_t n = (size_t)0x300 << (lc + lp);
    if (!d->literal || n != d->literal_count) {
        free(d->literal);
        d->literal = (uint16_t *)malloc(n * sizeof(uint16_t));
        if (!d->literal) {
            d->literal_count = 0;
            return 0;
        }
        d->literal_count = n;
    }
    d->lc = lc;
    d->lp = lp;
    d->pb = pb;
    return 1;
}

/* Decodes at most `limit` more bytes into the dictionary, never past its end. Returns how many it made. */
static uint32_t lzma_run(Lzma *d, uint32_t limit)
{
    uint32_t made = 0;
    const uint32_t pb_mask = (1u << d->pb) - 1, lp_mask = (1u << d->lp) - 1;
    uint8_t *const dict = d->dict;
    const uint32_t dsize = d->dsize;

    if (limit > dsize - d->dpos)
        limit = dsize - d->dpos;

    while (made < limit && !d->err) {
        if (d->rem_len) {                       /* the rest of a match that was cut short */
            uint32_t n = d->rem_len < limit - made ? d->rem_len : limit - made;
            uint32_t src = d->dpos >= d->rep0 + 1 ? d->dpos - d->rep0 - 1 : d->dpos + dsize - d->rep0 - 1;
            for (uint32_t i = 0; i < n; i++) {
                dict[d->dpos++] = dict[src];
                if (++src == dsize)
                    src = 0;
            }
            d->rem_len -= n;
            d->proc_pos += n;
            if (d->dvalid < dsize)
                d->dvalid = d->dvalid + n > dsize ? dsize : d->dvalid + n;
            made += n;
            continue;
        }

        const uint32_t pos_state = d->proc_pos & pb_mask;
        if (!rc_bit(d, &d->p.is_match[d->state][pos_state])) {
            /* a literal */
            uint32_t prev = d->proc_pos ? dict[d->dpos ? d->dpos - 1 : dsize - 1] : 0;
            uint16_t *probs = d->literal + 0x300 * (((d->proc_pos & lp_mask) << d->lc) + (prev >> (8 - d->lc)));
            uint32_t sym = 1;
            if (d->state >= 7) {
                if (d->rep0 >= d->dvalid) {
                    d->err = LZ_ERR_DATA;
                    break;
                }
                uint32_t mpos = d->dpos >= d->rep0 + 1 ? d->dpos - d->rep0 - 1 : d->dpos + dsize - d->rep0 - 1;
                uint32_t match = dict[mpos];
                do {
                    uint32_t mbit = (match >> 7) & 1;
                    match <<= 1;
                    uint32_t b = rc_bit(d, &probs[((1 + mbit) << 8) + sym]);
                    sym = (sym << 1) | b;
                    if (mbit != b)
                        break;
                } while (sym < 0x100);
            }
            while (sym < 0x100)
                sym = (sym << 1) | rc_bit(d, &probs[sym]);
            dict[d->dpos++] = (uint8_t)sym;
            d->proc_pos++;
            if (d->dvalid < dsize)
                d->dvalid++;
            made++;
            d->state = d->state < 4 ? 0 : (d->state < 10 ? d->state - 3 : d->state - 6);
            continue;
        }

        uint32_t len;
        if (!rc_bit(d, &d->p.is_rep[d->state])) {
            /* a new match */
            d->rep3 = d->rep2;
            d->rep2 = d->rep1;
            d->rep1 = d->rep0;
            len = len_decode(d, &d->p.len, pos_state);
            d->state = d->state < 7 ? 7 : 10;
            uint32_t len_state = len < kNumLenToPosStates ? len : kNumLenToPosStates - 1;
            uint32_t slot = rc_tree(d, d->p.pos_slot[len_state], 6);
            uint32_t dist;
            if (slot < 4) {
                dist = slot;
            } else {
                int direct = (int)(slot >> 1) - 1;
                dist = (2 | (slot & 1)) << direct;
                if (slot < kEndPosModelIndex) {
                    dist += rc_tree_reverse(d, d->p.pos_special + dist - slot - 1, direct);
                } else {
                    dist += rc_direct(d, direct - kNumAlignBits) << kNumAlignBits;
                    dist += rc_tree_reverse(d, d->p.align, kNumAlignBits);
                }
            }
            d->rep0 = dist;
            if (dist == 0xFFFFFFFFu) {           /* the end marker */
                d->err = LZ_EOF;
                break;
            }
        } else {
            if (!rc_bit(d, &d->p.is_rep_g0[d->state])) {
                if (!rc_bit(d, &d->p.is_rep0_long[d->state][pos_state])) {
                    /* a one-byte repeat */
                    d->state = d->state < 7 ? 9 : 11;
                    if (d->rep0 >= d->dvalid) {
                        d->err = LZ_ERR_DATA;
                        break;
                    }
                    uint32_t src = d->dpos >= d->rep0 + 1 ? d->dpos - d->rep0 - 1 : d->dpos + dsize - d->rep0 - 1;
                    dict[d->dpos++] = dict[src];
                    d->proc_pos++;
                    if (d->dvalid < dsize)
                        d->dvalid++;
                    made++;
                    continue;
                }
            } else {
                uint32_t dist;
                if (!rc_bit(d, &d->p.is_rep_g1[d->state])) {
                    dist = d->rep1;
                } else {
                    if (!rc_bit(d, &d->p.is_rep_g2[d->state])) {
                        dist = d->rep2;
                    } else {
                        dist = d->rep3;
                        d->rep3 = d->rep2;
                    }
                    d->rep2 = d->rep1;
                }
                d->rep1 = d->rep0;
                d->rep0 = dist;
            }
            len = len_decode(d, &d->p.rep_len, pos_state);
            d->state = d->state < 7 ? 8 : 11;
        }
        /* start copying the match */
        len += kMatchMinLen;
        if (d->rep0 >= d->dvalid) {
            d->err = LZ_ERR_DATA;
            break;
        }
        d->rem_len = len;
    }
    return made;
}

static void lzma_free(Lzma *d)
{
    free(d->literal);
    free(d->dict);
    d->literal = NULL;
    d->dict = NULL;
}

/* ------------------------------------------------------------ LZMA stage (7z's method 030101) */

typedef struct {
    LzStage base;
    Input in;
    Lzma d;
    uint64_t left;               /* output bytes still to hand out */
    uint32_t drain;              /* dictionary position up to which bytes were handed out */
    int started;
    int done;
} LzmaStage;

static int lzma_stage_read(LzStage *s, uint8_t *buf, uint32_t n, uint32_t *got)
{
    LzmaStage *z = (LzmaStage *)s;
    *got = 0;
    if (!z->started) {
        if (!rc_start(&z->d))
            return z->in.err ? z->in.err : LZ_ERR_DATA;
        z->started = 1;
    }
    while (*got < n) {
        if (z->d.dpos > z->drain) {                         /* bytes decoded but not yet handed out */
            uint32_t k = z->d.dpos - z->drain;
            if (k > n - *got)
                k = n - *got;
            memcpy(buf + *got, z->d.dict + z->drain, k);
            z->drain += k;
            *got += k;
            z->left -= k;
            continue;
        }
        if (z->drain == z->d.dsize) {                       /* the window is full: start over at its beginning */
            z->d.dpos = 0;
            z->drain = 0;
        }
        if (z->left == 0 || z->done)
            return LZ_EOF;
        uint64_t want = z->left;
        if (want > n - *got)
            want = n - *got;
        uint32_t made = lzma_run(&z->d, (uint32_t)(want > 0x40000000u ? 0x40000000u : want));
        if (z->d.err == LZ_EOF) {                           /* an end marker before the size: short stream */
            z->d.err = 0;
            z->done = 1;
        } else if (z->d.err) {
            return z->d.err;
        }
        if (made == 0 && z->d.rem_len == 0 && !z->done)
            return LZ_ERR_DATA;
    }
    return LZ_OK;
}

static void lzma_stage_destroy(LzStage *s)
{
    LzmaStage *z = (LzmaStage *)s;
    lzma_free(&z->d);
    in_close(&z->in);
    if (z->in.src)
        z->in.src->destroy(z->in.src);
    free(z);
}

static LzStage *lzma_make(lz_read_fn rd, void *ctx, LzStage *src, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);

LzStage *lz_lzma_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    return lzma_make(rd, ctx, NULL, offset, packed_size, props, props_len, unpacked_size, max_dict_bytes);
}

LzStage *lz_lzma_stage_on(LzStage *src, uint64_t packed_size, const uint8_t *props, uint32_t props_len,
    uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    return lzma_make(NULL, NULL, src, 0, packed_size, props, props_len, unpacked_size, max_dict_bytes);
}

static LzStage *lzma_make(lz_read_fn rd, void *ctx, LzStage *src, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    g_last_error = LZ_ERR_UNSUPPORTED;
    if (props_len < 5 || props[0] >= 9 * 5 * 5)
        return NULL;
    int lc = props[0] % 9, rest = props[0] / 9, lp = rest % 5, pb = rest / 5;
    uint32_t dict = (uint32_t)props[1] | ((uint32_t)props[2] << 8) | ((uint32_t)props[3] << 16) | ((uint32_t)props[4] << 24);
    if (dict < 4096)
        dict = 4096;
    if (unpacked_size < dict)
        dict = (uint32_t)unpacked_size > 4096 ? (uint32_t)unpacked_size : 4096;
    if (dict > max_dict_bytes)
        return NULL;
    LzmaStage *z = (LzmaStage *)calloc(1, sizeof *z);
    g_last_error = LZ_ERR_NOMEM;
    if (!z)
        return NULL;
    if (in_open(&z->in, rd, ctx, offset, packed_size) != 0) { free(z); return NULL; }
    z->in.src = src;
    z->d.in = &z->in;
    z->d.dict = (uint8_t *)malloc(dict);
    z->d.dsize = dict;
    if (!z->d.dict || !lzma_set_props(&z->d, lc, lp, pb)) {
        lzma_free(&z->d);
        in_close(&z->in);
        free(z);
        return NULL;
    }
    lzma_reset_state(&z->d);
    z->left = unpacked_size;
    z->base.read = lzma_stage_read;
    z->base.destroy = lzma_stage_destroy;
    g_last_error = 0;
    return &z->base;
}

/* ------------------------------------------------------------ LZMA2 stage (7z's method 21) */

typedef struct {
    LzStage base;
    Input in;
    Lzma d;
    uint64_t left;
    uint32_t drain;
    uint32_t chunk_left;         /* output bytes left in the current chunk */
    uint64_t chunk_pack_end;     /* where the current LZMA chunk's packed bytes end, in Input.taken terms */
    int chunk_lzma;              /* 1: LZMA chunk, 0: stored chunk */
    int need_dict_reset, need_props, need_state;
    int finished;
} Lzma2Stage;

static int lzma2_next_chunk(Lzma2Stage *z)
{
    int c = in_byte(&z->in);
    if (c < 0)
        return z->in.err ? z->in.err : LZ_ERR_DATA;
    if (c == 0) {
        z->finished = 1;
        return LZ_EOF;
    }
    if (c == 1 || c == 2) {                                  /* a stored chunk */
        if (c == 1) {
            z->d.proc_pos = 0;
            z->d.dvalid = 0;
            z->need_dict_reset = 0;
        } else if (z->need_dict_reset) {
            return LZ_ERR_DATA;
        }
        uint8_t h[2];
        if (!in_read(&z->in, h, 2))
            return LZ_ERR_DATA;
        z->chunk_left = (((uint32_t)h[0] << 8) | h[1]) + 1;
        z->chunk_lzma = 0;
        z->need_state = 1;
        return LZ_OK;
    }
    if (c < 0x80)
        return LZ_ERR_DATA;
    uint8_t h[4];
    if (!in_read(&z->in, h, 4))
        return LZ_ERR_DATA;
    uint32_t unpacked = ((((uint32_t)c & 0x1F) << 16) | ((uint32_t)h[0] << 8) | h[1]) + 1;
    uint32_t packed = (((uint32_t)h[2] << 8) | h[3]) + 1;
    int mode = (c >> 5) & 3;
    if (mode == 3) {
        z->d.proc_pos = 0;
        z->d.dvalid = 0;
        z->need_dict_reset = 0;
    } else if (z->need_dict_reset) {
        return LZ_ERR_DATA;
    }
    if (mode >= 2) {
        int pbyte = in_byte(&z->in);
        if (pbyte < 0 || pbyte >= 9 * 5 * 5)
            return LZ_ERR_DATA;
        int lc = pbyte % 9, rest = pbyte / 9, lp = rest % 5, pb = rest / 5;
        if (lc + lp > 4)
            return LZ_ERR_DATA;
        if (!lzma_set_props(&z->d, lc, lp, pb))
            return LZ_ERR_NOMEM;
        z->need_props = 0;
    } else if (z->need_props) {
        return LZ_ERR_DATA;
    }
    if (mode >= 1) {
        lzma_reset_state(&z->d);
        z->need_state = 0;
    } else if (z->need_state) {
        return LZ_ERR_DATA;
    }
    /* the chunk's packed bytes are its own little stream for the range decoder, five of them to start it */
    z->d.err = 0;
    z->chunk_left = unpacked;
    z->chunk_lzma = 1;
    z->chunk_pack_end = z->in.taken + packed;
    if (!rc_start(&z->d))
        return LZ_ERR_DATA;
    return LZ_OK;
}

/* A chunk's output is complete: the range decoder takes its last byte, and the next chunk starts right after. */
static int lzma2_end_chunk(Lzma2Stage *z)
{
    if (z->d.rem_len)
        return LZ_ERR_DATA;
    rc_norm(&z->d);
    if (z->d.err)
        return z->d.err;
    if (z->in.taken > z->chunk_pack_end)
        return LZ_ERR_DATA;
    while (z->in.taken < z->chunk_pack_end)
        if (in_byte(&z->in) < 0)
            return LZ_ERR_DATA;
    return LZ_OK;
}

static int lzma2_read(LzStage *s, uint8_t *buf, uint32_t n, uint32_t *got)
{
    Lzma2Stage *z = (Lzma2Stage *)s;
    *got = 0;
    while (*got < n) {
        if (z->d.dpos > z->drain) {
            uint32_t k = z->d.dpos - z->drain;
            if (k > n - *got)
                k = n - *got;
            memcpy(buf + *got, z->d.dict + z->drain, k);
            z->drain += k;
            *got += k;
            z->left -= k;
            continue;
        }
        if (z->drain == z->d.dsize) {
            z->d.dpos = 0;
            z->drain = 0;
        }
        if (z->left == 0 || z->finished)
            return LZ_EOF;
        if (z->chunk_left == 0) {
            int rc = lzma2_next_chunk(z);
            if (rc == LZ_EOF)
                return LZ_EOF;
            if (rc != LZ_OK)
                return rc;
        }
        uint32_t want = z->chunk_left;
        if (want > n - *got)
            want = n - *got;
        if (want > z->d.dsize - z->d.dpos)
            want = z->d.dsize - z->d.dpos;
        if (z->chunk_lzma) {
            uint32_t made = lzma_run(&z->d, want);
            if (z->d.err)
                return z->d.err == LZ_EOF ? LZ_ERR_DATA : z->d.err;
            z->chunk_left -= made;
            if (made == 0 && z->d.rem_len == 0)
                return LZ_ERR_DATA;
            if (z->chunk_left == 0) {
                int rc = lzma2_end_chunk(z);
                if (rc != LZ_OK)
                    return rc;
            }
        } else {                                               /* a stored chunk: copy it into the dictionary */
            if (!in_read(&z->in, z->d.dict + z->d.dpos, want))
                return z->in.err ? z->in.err : LZ_ERR_DATA;
            z->d.dpos += want;
            z->d.proc_pos += want;
            z->d.dvalid = z->d.dvalid + want > z->d.dsize ? z->d.dsize : z->d.dvalid + want;
            z->chunk_left -= want;
        }
    }
    return LZ_OK;
}

static void lzma2_destroy(LzStage *s)
{
    Lzma2Stage *z = (Lzma2Stage *)s;
    lzma_free(&z->d);
    in_close(&z->in);
    if (z->in.src)
        z->in.src->destroy(z->in.src);
    free(z);
}

static LzStage *lzma2_make(lz_read_fn rd, void *ctx, LzStage *src, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);

LzStage *lz_lzma2_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    return lzma2_make(rd, ctx, NULL, offset, packed_size, props, props_len, unpacked_size, max_dict_bytes);
}

LzStage *lz_lzma2_stage_on(LzStage *src, uint64_t packed_size, const uint8_t *props, uint32_t props_len,
    uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    return lzma2_make(NULL, NULL, src, 0, packed_size, props, props_len, unpacked_size, max_dict_bytes);
}

static LzStage *lzma2_make(lz_read_fn rd, void *ctx, LzStage *src, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes)
{
    g_last_error = LZ_ERR_UNSUPPORTED;
    if (props_len < 1 || props[0] > 40)
        return NULL;
    uint64_t dict = props[0] == 40 ? 0xFFFFFFFFu : ((uint64_t)(2 | (props[0] & 1)) << (props[0] / 2 + 11));
    if (dict < 4096)
        dict = 4096;
    if (unpacked_size < dict)
        dict = unpacked_size > 4096 ? unpacked_size : 4096;
    if (dict > max_dict_bytes)
        return NULL;
    Lzma2Stage *z = (Lzma2Stage *)calloc(1, sizeof *z);
    g_last_error = LZ_ERR_NOMEM;
    if (!z)
        return NULL;
    if (in_open(&z->in, rd, ctx, offset, packed_size) != 0) { free(z); return NULL; }
    z->in.src = src;
    z->d.in = &z->in;
    z->d.dsize = (uint32_t)dict;
    z->d.dict = (uint8_t *)malloc((size_t)dict);
    if (!z->d.dict) {
        in_close(&z->in);
        free(z);
        return NULL;
    }
    z->need_dict_reset = z->need_props = z->need_state = 1;
    z->left = unpacked_size;
    z->base.read = lzma2_read;
    z->base.destroy = lzma2_destroy;
    g_last_error = 0;
    return &z->base;
}

/* ------------------------------------------------------------ filters */

typedef struct {
    LzStage base;
    LzStage *src;
    uint8_t *buf;
    uint32_t start, end;         /* converted bytes ready to hand out: [start, end) */
    uint32_t filled;             /* bytes in buf, converted or waiting for the next ones */
    uint32_t x86_state, ip;
    uint32_t distance;
    uint8_t history[256];
    int src_done;
    int kind;                    /* 0 x86, 1 delta */
} Filter;

enum { FILTER_BUF = 32768 };

static uint32_t x86_convert(uint8_t *data, uint32_t size, uint32_t ip, uint32_t *state)
{
    static const uint8_t allowed[8] = { 1, 1, 1, 0, 1, 0, 0, 0 };
    static const uint8_t bitnum[8] = { 0, 1, 2, 2, 3, 3, 3, 3 };
#define MSB(b) ((b) == 0 || (b) == 0xFF)
    uint32_t pos = 0, prev_pos = (uint32_t)-1, prev_mask = *state & 7;
    if (size < 5)
        return 0;
    ip += 5;
    for (;;) {
        uint8_t *p = data + pos;
        uint8_t *limit = data + size - 4;
        for (; p < limit; p++)
            if ((*p & 0xFE) == 0xE8)
                break;
        pos = (uint32_t)(p - data);
        if (p >= limit)
            break;
        prev_pos = pos - prev_pos;
        if (prev_pos > 3) {
            prev_mask = 0;
        } else {
            prev_mask = (prev_mask << ((int)prev_pos - 1)) & 7;
            if (prev_mask != 0) {
                uint8_t b = p[4 - bitnum[prev_mask]];
                if (!allowed[prev_mask] || MSB(b)) {
                    prev_pos = pos;
                    prev_mask = ((prev_mask << 1) & 7) | 1;
                    pos++;
                    continue;
                }
            }
        }
        prev_pos = pos;
        if (MSB(p[4])) {
            uint32_t src = ((uint32_t)p[4] << 24) | ((uint32_t)p[3] << 16) | ((uint32_t)p[2] << 8) | p[1];
            uint32_t dest;
            for (;;) {
                dest = src - (ip + pos);
                if (prev_mask == 0)
                    break;
                int index = bitnum[prev_mask] * 8;
                uint8_t b = (uint8_t)(dest >> (24 - index));
                if (!MSB(b))
                    break;
                src = dest ^ ((1u << (32 - index)) - 1);
            }
            p[4] = (uint8_t)(~(((dest >> 24) & 1) - 1));
            p[3] = (uint8_t)(dest >> 16);
            p[2] = (uint8_t)(dest >> 8);
            p[1] = (uint8_t)dest;
            pos += 5;
        } else {
            prev_mask = ((prev_mask << 1) & 7) | 1;
            pos++;
        }
    }
    prev_pos = pos - prev_pos;
    *state = prev_pos > 3 ? 0 : ((prev_mask << ((int)prev_pos - 1)) & 7);
    return pos;
#undef MSB
}

static int filter_read(LzStage *s, uint8_t *buf, uint32_t n, uint32_t *got)
{
    Filter *f = (Filter *)s;
    *got = 0;
    while (*got < n) {
        if (f->start < f->end) {
            uint32_t k = f->end - f->start;
            if (k > n - *got)
                k = n - *got;
            memcpy(buf + *got, f->buf + f->start, k);
            f->start += k;
            *got += k;
            continue;
        }
        if (f->src_done && f->filled == f->start)
            return LZ_EOF;
        /* keep the unconverted tail, top the buffer up from the stage below, convert what can be */
        uint32_t tail = f->filled - f->end;
        memmove(f->buf, f->buf + f->end, tail);
        f->start = f->end = 0;
        f->filled = tail;
        if (!f->src_done) {
            uint32_t got_in = 0;
            int rc = f->src->read(f->src, f->buf + f->filled, FILTER_BUF - f->filled, &got_in);
            if (rc < 0)
                return rc;
            f->filled += got_in;
            if (rc == LZ_EOF)
                f->src_done = 1;
        }
        if (f->kind == 0) {
            uint32_t done = x86_convert(f->buf, f->filled, f->ip, &f->x86_state);
            f->ip += done;
            f->end = f->src_done ? f->filled : done;           /* the last few bytes can't hold an instruction */
        } else {
            /* delta: out[i] = in[i] + out[i - distance], from a 256-byte history of the output */
            for (uint32_t i = 0; i < f->filled; i++) {
                uint8_t prev = f->history[(uint8_t)(f->ip - f->distance)];
                uint8_t out = (uint8_t)(f->buf[i] + prev);
                f->buf[i] = out;
                f->history[(uint8_t)f->ip] = out;
                f->ip++;
            }
            f->end = f->filled;
        }
        if (f->end == 0 && f->src_done)
            return LZ_EOF;
        if (f->end == 0 && f->filled == FILTER_BUF)
            return LZ_ERR_DATA;
    }
    return LZ_OK;
}

static void filter_destroy(LzStage *s)
{
    Filter *f = (Filter *)s;
    if (f->src)
        f->src->destroy(f->src);
    free(f->buf);
    free(f);
}

static LzStage *make_filter(LzStage *src, int kind, uint32_t distance)
{
    Filter *f = (Filter *)calloc(1, sizeof *f);
    if (!f) { g_last_error = LZ_ERR_NOMEM; return NULL; }
    f->buf = (uint8_t *)malloc(FILTER_BUF);
    if (!f->buf) { free(f); g_last_error = LZ_ERR_NOMEM; return NULL; }
    f->src = src;
    f->kind = kind;
    f->distance = distance;
    f->base.read = filter_read;
    f->base.destroy = filter_destroy;
    return &f->base;
}

LzStage *lz_bcj_x86_stage(LzStage *src) { return make_filter(src, 0, 0); }

LzStage *lz_delta_stage(LzStage *src, uint32_t distance)
{
    if (distance < 1 || distance > 256) { g_last_error = LZ_ERR_UNSUPPORTED; return NULL; }
    return make_filter(src, 1, distance);
}
