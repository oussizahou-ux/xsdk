#include "zipcore.h"

#include <stdlib.h>
#include <string.h>

#define WSIZE 32768u
#define INBUF 16384u

/* ------------------------------------------------------------ CRC-32 */

static uint32_t crc_table[256];
static int crc_ready;

static void crc_init(void)
{
    if (crc_ready)
        return;
    for (uint32_t i = 0; i < 256; i++) {
        uint32_t c = i;
        for (int k = 0; k < 8; k++)
            c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : (c >> 1);
        crc_table[i] = c;
    }
    crc_ready = 1;
}

static uint32_t crc_update(uint32_t crc, const uint8_t *p, uint32_t n)
{
    crc = ~crc;
    while (n--)
        crc = crc_table[(crc ^ *p++) & 0xFF] ^ (crc >> 8);
    return ~crc;
}

uint32_t zc_crc32(uint32_t crc, const uint8_t *data, uint32_t n)
{
    crc_init();
    return crc_update(crc, data, n);
}

/* ------------------------------------------------------------ helpers */

static uint32_t rd16(const uint8_t *p) { return p[0] | (p[1] << 8); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static int src_read(const zc_source *s, uint64_t off, void *buf, uint32_t len)
{
    if (off + len > s->size)
        return ZC_ERR_FORMAT;
    return s->read(s->ctx, off, buf, len) == 0 ? ZC_OK : ZC_ERR_IO;
}

const char *zc_strerror(int code)
{
    switch (code) {
    case ZC_OK: return "ok";
    case ZC_ERR_IO: return "read error";
    case ZC_ERR_FORMAT: return "not a valid zip file";
    case ZC_ERR_UNSUPPORTED: return "unsupported (encrypted, zip64 or unknown method)";
    case ZC_ERR_CRC: return "CRC mismatch (file is corrupt)";
    case ZC_ERR_DATA: return "corrupt compressed data";
    case ZC_ERR_SINK: return "write error";
    case ZC_ERR_NOMEM: return "out of memory";
    case ZC_ERR_PATH: return "unsafe path in archive";
    case ZC_ERR_PASSWORD: return "this file is protected: enter its password";
    case ZC_ERR_BADPASS: return "wrong password";
    }
    return "unknown error";
}

/* ------------------------------------------------------------ archive */

int zc_open(zc_archive *a, const zc_source *src)
{
    memset(a, 0, sizeof *a);
    a->src = *src;
    if (src->size < 22)
        return ZC_ERR_FORMAT;

    uint32_t tail = src->size < 65557u + 22u ? (uint32_t)src->size : 65557u + 22u;
    uint8_t *buf = (uint8_t *)malloc(tail);
    if (!buf)
        return ZC_ERR_NOMEM;
    int rc = src_read(src, src->size - tail, buf, tail);
    if (rc != ZC_OK) {
        free(buf);
        return rc;
    }

    int found = -1;
    for (int i = (int)tail - 22; i >= 0; i--) {
        if (rd32(buf + i) == 0x06054b50u) {
            uint32_t comment = rd16(buf + i + 20);
            if ((uint32_t)i + 22 + comment <= tail) {
                found = i;
                break;
            }
        }
    }
    if (found < 0) {
        free(buf);
        return ZC_ERR_FORMAT;
    }

    const uint8_t *e = buf + found;
    uint32_t this_disk = rd16(e + 4), cd_disk = rd16(e + 6);
    uint32_t total = rd16(e + 10);
    uint32_t cd_size = rd32(e + 12);
    uint32_t cd_off = rd32(e + 16);
    free(buf);

    if (total == 0xFFFFu || cd_size == 0xFFFFFFFFu || cd_off == 0xFFFFFFFFu)
        return ZC_ERR_UNSUPPORTED;      /* zip64 */
    if (this_disk != 0 || cd_disk != 0)
        return ZC_ERR_UNSUPPORTED;      /* multi-disk */
    if ((uint64_t)cd_off + cd_size > src->size)
        return ZC_ERR_FORMAT;

    a->count = total;
    a->cd_offset = cd_off;
    a->cd_size = cd_size;
    a->cur_off = cd_off;
    a->cur_idx = 0;
    return ZC_OK;
}

void zc_rewind(zc_archive *a)
{
    a->cur_off = a->cd_offset;
    a->cur_idx = 0;
}

int zc_next(zc_archive *a, zc_entry *e)
{
    if (a->cur_idx >= a->count)
        return 0;

    uint8_t h[46];
    if (a->cur_off + 46u > a->cd_offset + a->cd_size)
        return ZC_ERR_FORMAT;
    int rc = src_read(&a->src, a->cur_off, h, 46);
    if (rc != ZC_OK)
        return rc;
    if (rd32(h) != 0x02014b50u)
        return ZC_ERR_FORMAT;

    uint32_t nlen = rd16(h + 28), xlen = rd16(h + 30), clen = rd16(h + 32);
    if (nlen == 0 || nlen >= sizeof e->name)
        return ZC_ERR_UNSUPPORTED;
    if (a->cur_off + 46u + nlen + xlen + clen > a->cd_offset + a->cd_size)
        return ZC_ERR_FORMAT;

    memset(e, 0, sizeof *e);
    rc = src_read(&a->src, a->cur_off + 46u, e->name, nlen);
    if (rc != ZC_OK)
        return rc;
    e->name[nlen] = 0;
    e->flags = rd16(h + 8);
    e->method = rd16(h + 10);
    e->crc32 = rd32(h + 16);
    e->comp_size = rd32(h + 20);
    e->uncomp_size = rd32(h + 24);
    e->local_offset = rd32(h + 42);
    e->mod_time = (uint16_t)rd16(h + 12);
    e->is_dir = e->name[nlen - 1] == '/' || e->name[nlen - 1] == '\\';

    a->cur_off += 46u + nlen + xlen + clen;
    a->cur_idx++;
    return 1;
}

int zc_safe_path(const char *name)
{
    if (!name || !*name)
        return 0;
    if (name[0] == '/' || name[0] == '\\')
        return 0;
    for (const char *p = name; *p; p++) {
        if (*p == ':' || (unsigned char)*p < 32)
            return 0;
    }
    const char *p = name;
    while (*p) {
        const char *q = p;
        while (*q && *q != '/' && *q != '\\')
            q++;
        size_t len = (size_t)(q - p);
        if (len == 2 && p[0] == '.' && p[1] == '.')
            return 0;
        p = *q ? q + 1 : q;
    }
    return 1;
}

/* ------------------------------------------------------------ inflate */

typedef struct {
    int16_t count[16];
    int16_t symbol[288];
} huff;

typedef struct {
    uint32_t k0, k1, k2;     /* ZipCrypto keys */
    int crypt;
} Keys;

typedef struct {
    Keys keys;
    const zc_archive *a;
    uint64_t in_off;
    uint32_t in_remaining;
    uint8_t *in_buf;
    uint32_t in_pos, in_len;
    uint32_t bitbuf;
    int bitcnt;
    uint8_t *win;
    uint32_t wpos;
    uint64_t total_out;
    uint64_t limit;
    uint32_t crc;
    zc_sink sink;
    void *sink_ctx;
    int err;
} istate;

static uint32_t crc_byte(uint32_t crc, uint8_t b) { return crc_table[(crc ^ b) & 0xFF] ^ (crc >> 8); }

static void keys_update(Keys *k, uint8_t c)
{
    k->k0 = crc_byte(k->k0, c);
    k->k1 = (k->k1 + (k->k0 & 0xFF)) * 134775813u + 1u;
    k->k2 = crc_byte(k->k2, (uint8_t)(k->k1 >> 24));
}

static void keys_init(Keys *k, const char *pw)
{
    crc_init();
    k->k0 = 0x12345678u;
    k->k1 = 0x23456789u;
    k->k2 = 0x34567890u;
    for (; *pw; pw++)
        keys_update(k, (uint8_t)*pw);
}

static void keys_decrypt(Keys *k, uint8_t *p, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        uint32_t t = (k->k2 & 0xFFFF) | 2u;
        uint8_t plain = (uint8_t)(p[i] ^ (((t * (t ^ 1u)) >> 8) & 0xFF));
        keys_update(k, plain);
        p[i] = plain;
    }
}

static int refill(istate *s)
{
    if (s->in_remaining == 0)
        return 0;
    uint32_t n = s->in_remaining < INBUF ? s->in_remaining : INBUF;
    int rc = src_read(&s->a->src, s->in_off, s->in_buf, n);
    if (rc != ZC_OK) {
        s->err = rc;
        return 0;
    }
    if (s->keys.crypt)
        keys_decrypt(&s->keys, s->in_buf, n);
    s->in_off += n;
    s->in_remaining -= n;
    s->in_pos = 0;
    s->in_len = n;
    return 1;
}

static uint32_t getbits(istate *s, int n)
{
    while (s->bitcnt < n) {
        if (s->in_pos >= s->in_len && !refill(s)) {
            if (!s->err)
                s->err = ZC_ERR_DATA;
            return 0;
        }
        s->bitbuf |= (uint32_t)s->in_buf[s->in_pos++] << s->bitcnt;
        s->bitcnt += 8;
    }
    uint32_t v = s->bitbuf & ((1u << n) - 1u);
    s->bitbuf >>= n;
    s->bitcnt -= n;
    return v;
}

static void flush_window(istate *s)
{
    if (s->wpos) {
        s->crc = crc_update(s->crc, s->win, s->wpos);
        if (s->sink(s->sink_ctx, s->win, s->wpos) != 0 && !s->err)
            s->err = ZC_ERR_SINK;
        s->wpos = 0;
    }
}

static void out_byte(istate *s, uint8_t c)
{
    s->win[s->wpos++] = c;
    s->total_out++;
    if (s->wpos == WSIZE)
        flush_window(s);
}

static int construct(huff *h, const int16_t *length, int n)
{
    int offs[16];
    for (int len = 0; len <= 15; len++)
        h->count[len] = 0;
    for (int sym = 0; sym < n; sym++)
        h->count[length[sym]]++;
    if (h->count[0] == n)
        return 0;
    int left = 1;
    for (int len = 1; len <= 15; len++) {
        left <<= 1;
        left -= h->count[len];
        if (left < 0)
            return left;
    }
    offs[1] = 0;
    for (int len = 1; len < 15; len++)
        offs[len + 1] = offs[len] + h->count[len];
    for (int sym = 0; sym < n; sym++)
        if (length[sym] != 0)
            h->symbol[offs[length[sym]]++] = (int16_t)sym;
    return left;
}

static int decode(istate *s, const huff *h)
{
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; len++) {
        code |= (int)getbits(s, 1);
        if (s->err)
            return -1;
        int count = h->count[len];
        if (code - count < first)
            return h->symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

static int codes(istate *s, const huff *lencode, const huff *distcode)
{
    static const int16_t lens[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27,
                                     31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const int16_t lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2,
                                     2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const int16_t dists[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129,
                                      193, 257, 385, 513, 769, 1025, 1537, 2049, 3073, 4097,
                                      6145, 8193, 12289, 16385, 24577};
    static const int16_t dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6,
                                     6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    int symbol;
    do {
        symbol = decode(s, lencode);
        if (s->err)
            return s->err;
        if (symbol < 0)
            return ZC_ERR_DATA;
        if (symbol < 256) {
            out_byte(s, (uint8_t)symbol);
        } else if (symbol > 256) {
            symbol -= 257;
            if (symbol >= 29)
                return ZC_ERR_DATA;
            uint32_t len = (uint32_t)lens[symbol] + getbits(s, lext[symbol]);
            int ds = decode(s, distcode);
            if (s->err)
                return s->err;
            if (ds < 0 || ds >= 30)
                return ZC_ERR_DATA;
            uint32_t dist = (uint32_t)dists[ds] + getbits(s, dext[ds]);
            if (s->err)
                return s->err;
            if (dist > s->total_out)
                return ZC_ERR_DATA;
            while (len--)
                out_byte(s, s->win[(s->wpos - dist) & (WSIZE - 1u)]);
        }
        if (s->err)
            return s->err;
        if (s->total_out > s->limit)
            return ZC_ERR_DATA;
    } while (symbol != 256);
    return 0;
}

static int stored_block(istate *s)
{
    s->bitbuf = 0;
    s->bitcnt = 0;
    uint32_t len = getbits(s, 16);
    uint32_t nlen = getbits(s, 16);
    if (s->err)
        return s->err;
    if (len != (~nlen & 0xFFFFu))
        return ZC_ERR_DATA;
    while (len) {
        if (s->in_pos >= s->in_len && !refill(s))
            return s->err ? s->err : ZC_ERR_DATA;
        uint32_t n = s->in_len - s->in_pos;
        if (n > len)
            n = len;
        for (uint32_t i = 0; i < n; i++)
            out_byte(s, s->in_buf[s->in_pos + i]);
        s->in_pos += n;
        len -= n;
        if (s->err)
            return s->err;
        if (s->total_out > s->limit)
            return ZC_ERR_DATA;
    }
    return 0;
}

static int fixed_block(istate *s)
{
    int16_t lengths[288];
    huff lencode, distcode;
    int i;
    for (i = 0; i < 144; i++) lengths[i] = 8;
    for (; i < 256; i++) lengths[i] = 9;
    for (; i < 280; i++) lengths[i] = 7;
    for (; i < 288; i++) lengths[i] = 8;
    construct(&lencode, lengths, 288);
    for (i = 0; i < 30; i++) lengths[i] = 5;
    construct(&distcode, lengths, 30);
    return codes(s, &lencode, &distcode);
}

static int dynamic_block(istate *s)
{
    static const int16_t order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
    int16_t lengths[320];
    huff lencode, distcode;

    int nlen = (int)getbits(s, 5) + 257;
    int ndist = (int)getbits(s, 5) + 1;
    int ncode = (int)getbits(s, 4) + 4;
    if (s->err)
        return s->err;
    if (nlen > 286 || ndist > 30)
        return ZC_ERR_DATA;

    int index;
    for (index = 0; index < ncode; index++)
        lengths[order[index]] = (int16_t)getbits(s, 3);
    for (; index < 19; index++)
        lengths[order[index]] = 0;
    if (s->err)
        return s->err;
    if (construct(&lencode, lengths, 19) != 0)
        return ZC_ERR_DATA;

    index = 0;
    while (index < nlen + ndist) {
        int symbol = decode(s, &lencode);
        if (s->err)
            return s->err;
        if (symbol < 0)
            return ZC_ERR_DATA;
        if (symbol < 16) {
            lengths[index++] = (int16_t)symbol;
        } else {
            int len = 0, rep;
            if (symbol == 16) {
                if (index == 0)
                    return ZC_ERR_DATA;
                len = lengths[index - 1];
                rep = 3 + (int)getbits(s, 2);
            } else if (symbol == 17) {
                rep = 3 + (int)getbits(s, 3);
            } else {
                rep = 11 + (int)getbits(s, 7);
            }
            if (s->err)
                return s->err;
            if (index + rep > nlen + ndist)
                return ZC_ERR_DATA;
            while (rep--)
                lengths[index++] = (int16_t)len;
        }
    }
    if (lengths[256] == 0)
        return ZC_ERR_DATA;

    int err = construct(&lencode, lengths, nlen);
    if (err && (err < 0 || nlen != lencode.count[0] + lencode.count[1]))
        return ZC_ERR_DATA;
    err = construct(&distcode, lengths + nlen, ndist);
    if (err && (err < 0 || ndist != distcode.count[0] + distcode.count[1]))
        return ZC_ERR_DATA;
    return codes(s, &lencode, &distcode);
}

static int inflate_entry(istate *s)
{
    int last, rc;
    do {
        last = (int)getbits(s, 1);
        uint32_t type = getbits(s, 2);
        if (s->err)
            return s->err;
        switch (type) {
        case 0: rc = stored_block(s); break;
        case 1: rc = fixed_block(s); break;
        case 2: rc = dynamic_block(s); break;
        default: rc = ZC_ERR_DATA; break;
        }
        if (rc != 0)
            return rc;
    } while (!last);
    flush_window(s);
    return s->err;
}

/* ------------------------------------------------------------ extract */

int zc_extract(zc_archive *a, const zc_entry *e, zc_sink sink, void *sink_ctx)
{
    return zc_extract_pw(a, e, sink, sink_ctx, NULL);
}

int zc_extract_pw(zc_archive *a, const zc_entry *e, zc_sink sink, void *sink_ctx, const char *password)
{
    crc_init();
    if (e->is_dir)
        return ZC_OK;
    if (e->flags & 0x40u)
        return ZC_ERR_UNSUPPORTED;      /* strong encryption: not supported */
    const int protected_file = (e->flags & 1u) != 0;
    if (e->method != 0 && e->method != 8)
        return ZC_ERR_UNSUPPORTED;
    if (e->comp_size == 0xFFFFFFFFu || e->uncomp_size == 0xFFFFFFFFu || e->local_offset == 0xFFFFFFFFu)
        return ZC_ERR_UNSUPPORTED;      /* zip64 */
    if (protected_file && !password)
        return ZC_ERR_PASSWORD;

    uint8_t lh[30];
    int rc = src_read(&a->src, e->local_offset, lh, 30);
    if (rc != ZC_OK)
        return rc;
    if (rd32(lh) != 0x04034b50u)
        return ZC_ERR_FORMAT;
    uint64_t data_off = (uint64_t)e->local_offset + 30u + rd16(lh + 26) + rd16(lh + 28);
    uint32_t comp = e->comp_size;
    if (data_off + comp > a->src.size)
        return ZC_ERR_FORMAT;

    Keys keys;
    memset(&keys, 0, sizeof keys);
    if (protected_file) {
        /* the 12-byte encryption header: its last byte says the password is right */
        uint8_t eh[12];
        if (comp < 12 || src_read(&a->src, data_off, eh, 12) != ZC_OK)
            return ZC_ERR_FORMAT;
        keys_init(&keys, password);
        keys.crypt = 1;
        keys_decrypt(&keys, eh, 12);
        uint8_t check = (e->flags & 8u) ? (uint8_t)(e->mod_time >> 8) : (uint8_t)(e->crc32 >> 24);
        if (eh[11] != check)
            return ZC_ERR_BADPASS;
        data_off += 12;
        comp -= 12;
    }

    istate s;
    memset(&s, 0, sizeof s);
    s.keys = keys;
    s.a = a;
    s.in_off = data_off;
    s.in_remaining = comp;
    s.limit = e->uncomp_size;
    s.sink = sink;
    s.sink_ctx = sink_ctx;
    s.in_buf = (uint8_t *)malloc(INBUF);
    s.win = (uint8_t *)malloc(WSIZE);
    if (!s.in_buf || !s.win) {
        free(s.in_buf);
        free(s.win);
        return ZC_ERR_NOMEM;
    }

    if (e->method == 0) {
        if (comp != e->uncomp_size) {
            rc = ZC_ERR_FORMAT;
        } else {
            rc = ZC_OK;
            uint32_t left = comp;
            while (left && rc == ZC_OK) {
                uint32_t n = left < INBUF ? left : INBUF;
                rc = src_read(&a->src, s.in_off, s.in_buf, n);
                if (rc != ZC_OK)
                    break;
                if (s.keys.crypt)
                    keys_decrypt(&s.keys, s.in_buf, n);
                s.crc = crc_update(s.crc, s.in_buf, n);
                if (sink(sink_ctx, s.in_buf, n) != 0)
                    rc = ZC_ERR_SINK;
                s.in_off += n;
                left -= n;
                s.total_out += n;
            }
        }
    } else {
        rc = inflate_entry(&s);
    }

    if (rc == ZC_OK) {
        if (s.total_out != e->uncomp_size)
            rc = ZC_ERR_DATA;
        else if (s.crc != e->crc32)
            rc = ZC_ERR_CRC;
    }
    free(s.in_buf);
    free(s.win);
    return rc;
}

/* Raw deflate: decodes a deflate stream that is not inside a ZIP (used for gzip). `offset` is where the
 * compressed bytes start, `comp_size` how many there are, `uncomp_size` the expected output size. */
int zc_inflate_raw(const zc_source *src, uint64_t offset, uint32_t comp_size, uint32_t uncomp_size,
                   zc_sink sink, void *sink_ctx)
{
    crc_init();
    zc_archive a;
    memset(&a, 0, sizeof a);
    a.src = *src;
    istate s;
    memset(&s, 0, sizeof s);
    s.a = &a;
    s.in_off = offset;
    s.in_remaining = comp_size;
    s.limit = uncomp_size;
    s.sink = sink;
    s.sink_ctx = sink_ctx;
    s.in_buf = (uint8_t *)malloc(INBUF);
    s.win = (uint8_t *)malloc(WSIZE);
    if (!s.in_buf || !s.win) {
        free(s.in_buf);
        free(s.win);
        return ZC_ERR_NOMEM;
    }
    const int rc = inflate_entry(&s);
    free(s.in_buf);
    free(s.win);
    return rc == 0 ? ZC_OK : rc;
}
