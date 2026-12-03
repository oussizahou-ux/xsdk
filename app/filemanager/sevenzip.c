#include "sevenzip.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lzma.h"
#include "crypto.h"

enum {
    MAX_CODERS = 8,
    MAX_PACKED = 4,
    MAX_HEADER = 256u * 1024u * 1024u,
    MAX_FILES = 2000000u,
    MAX_DICT = 96u * 1024u * 1024u,         /* the console has 512 MB for everything */
    SIGNATURE_HEADER = 32
};

typedef struct {
    uint8_t id[8];
    uint32_t id_len;
    uint8_t props[32];
    uint32_t props_len;
    uint32_t num_in, num_out;
} SzCoder;

struct SzFolder {
    uint32_t num_coders;
    SzCoder coders[MAX_CODERS];
    uint32_t num_bind;
    uint32_t bind_in[MAX_CODERS], bind_out[MAX_CODERS];
    uint32_t num_packed;
    uint32_t packed_in[MAX_PACKED];
    uint64_t unpack[MAX_CODERS];            /* the size of each coder's output */
    uint64_t pack_offset;                   /* where this folder's first packed stream starts, from the signature header's end */
    uint64_t pack_size[MAX_PACKED];
    uint32_t main_out;                      /* the output nobody else reads: the folder's result */
    uint32_t crc;
    int crc_defined;
    uint32_t num_sub;                       /* files inside it */
};

/* what a StreamsInfo holds while it is read */
typedef struct {
    uint64_t pack_pos;
    uint32_t num_pack;
    uint64_t *pack_sizes;
    uint32_t num_folders;
    SzFolder *folders;
    uint64_t *sub_sizes;                    /* for every file with data, in order */
    uint32_t *sub_crc;
    uint8_t *sub_crc_defined;
    uint32_t num_sub;
} Streams;

/* ------------------------------------------------------------ reading the header's numbers */

typedef struct {
    const uint8_t *p, *end;
    int err;
} Rd;

static uint8_t rd_u8(Rd *r)
{
    if (r->p >= r->end) {
        r->err = 1;
        return 0;
    }
    return *r->p++;
}

static uint32_t rd_u32(Rd *r)
{
    uint32_t v = 0;
    for (int i = 0; i < 4; i++)
        v |= (uint32_t)rd_u8(r) << (8 * i);
    return v;
}

static uint64_t rd_num(Rd *r)
{
    uint8_t first = rd_u8(r), mask = 0x80;
    uint64_t value = 0;
    for (int i = 0; i < 8; i++) {
        if ((first & mask) == 0) {
            uint64_t high = first & (uint8_t)(mask - 1);
            return value + (high << (8 * i));
        }
        value |= (uint64_t)rd_u8(r) << (8 * i);
        mask >>= 1;
    }
    return value;
}

static const uint8_t *rd_bytes(Rd *r, uint64_t n)
{
    if (n > (uint64_t)(r->end - r->p)) {
        r->err = 1;
        return NULL;
    }
    const uint8_t *p = r->p;
    r->p += n;
    return p;
}

static void rd_bits(Rd *r, uint8_t *out, uint32_t count)
{
    uint8_t byte = 0;
    for (uint32_t i = 0; i < count; i++) {
        if ((i & 7) == 0)
            byte = rd_u8(r);
        out[i] = (byte >> (7 - (i & 7))) & 1;
    }
}

static void rd_digests(Rd *r, uint32_t n, uint32_t *crc, uint8_t *defined)
{
    uint8_t all = rd_u8(r);
    if (all)
        memset(defined, 1, n);
    else
        rd_bits(r, defined, n);
    for (uint32_t i = 0; i < n; i++)
        if (defined[i])
            crc[i] = rd_u32(r);
}

/* ------------------------------------------------------------ StreamsInfo */

static void streams_free(Streams *s)
{
    free(s->pack_sizes);
    free(s->folders);
    free(s->sub_sizes);
    free(s->sub_crc);
    free(s->sub_crc_defined);
    memset(s, 0, sizeof *s);
}

static int parse_folder(Rd *r, SzFolder *f)
{
    memset(f, 0, sizeof *f);
    uint64_t nc = rd_num(r);
    if (nc < 1 || nc > MAX_CODERS)
        return SZ_ERR_UNSUPPORTED;
    f->num_coders = (uint32_t)nc;
    uint32_t total_in = 0, total_out = 0;
    for (uint32_t i = 0; i < f->num_coders; i++) {
        SzCoder *c = &f->coders[i];
        uint8_t flag = rd_u8(r);
        c->id_len = flag & 0x0F;
        if (c->id_len > sizeof c->id || (flag & 0x80))
            return SZ_ERR_UNSUPPORTED;
        const uint8_t *id = rd_bytes(r, c->id_len);
        if (id)
            memcpy(c->id, id, c->id_len);
        c->num_in = c->num_out = 1;
        if (flag & 0x10) {
            c->num_in = (uint32_t)rd_num(r);
            c->num_out = (uint32_t)rd_num(r);
            if (c->num_in > 8 || c->num_out > 8)
                return SZ_ERR_UNSUPPORTED;
        }
        if (flag & 0x20) {
            uint64_t n = rd_num(r);
            const uint8_t *p = rd_bytes(r, n);
            if (!p || n > sizeof c->props)
                return SZ_ERR_UNSUPPORTED;
            memcpy(c->props, p, n);
            c->props_len = (uint32_t)n;
        }
        total_in += c->num_in;
        total_out += c->num_out;
    }
    if (total_out < 1 || total_out - 1 > MAX_CODERS)
        return SZ_ERR_UNSUPPORTED;
    f->num_bind = total_out - 1;
    for (uint32_t i = 0; i < f->num_bind; i++) {
        f->bind_in[i] = (uint32_t)rd_num(r);
        f->bind_out[i] = (uint32_t)rd_num(r);
    }
    if (total_in < f->num_bind)
        return SZ_ERR_FORMAT;
    f->num_packed = total_in - f->num_bind;
    if (f->num_packed < 1 || f->num_packed > MAX_PACKED)
        return SZ_ERR_UNSUPPORTED;
    if (f->num_packed == 1) {
        for (uint32_t i = 0; i < total_in; i++) {
            int bound = 0;
            for (uint32_t b = 0; b < f->num_bind; b++)
                bound |= f->bind_in[b] == i;
            if (!bound)
                f->packed_in[0] = i;
        }
    } else {
        for (uint32_t i = 0; i < f->num_packed; i++)
            f->packed_in[i] = (uint32_t)rd_num(r);
    }
    f->main_out = 0;
    for (uint32_t o = 0; o < total_out; o++) {
        int used = 0;
        for (uint32_t b = 0; b < f->num_bind; b++)
            used |= f->bind_out[b] == o;
        if (!used)
            f->main_out = o;
    }
    return r->err ? SZ_ERR_FORMAT : SZ_OK;
}

static int parse_streams(Rd *r, Streams *s)
{
    memset(s, 0, sizeof *s);
    uint32_t *folder_crc = NULL;
    uint8_t *folder_crc_defined = NULL;
    int rc = SZ_OK;
    int have_substreams = 0;
    int sizes_read = 0;

    for (;;) {
        uint8_t t = rd_u8(r);
        if (r->err) { rc = SZ_ERR_FORMAT; break; }
        if (t == 0x00)
            break;
        if (t == 0x06) {                                    /* PackInfo */
            s->pack_pos = rd_num(r);
            uint64_t n = rd_num(r);
            if (n > MAX_FILES) { rc = SZ_ERR_FORMAT; break; }
            s->num_pack = (uint32_t)n;
            s->pack_sizes = (uint64_t *)calloc(n ? n : 1, sizeof(uint64_t));
            if (!s->pack_sizes) { rc = SZ_ERR_NOMEM; break; }
            for (;;) {
                uint8_t t2 = rd_u8(r);
                if (r->err) { rc = SZ_ERR_FORMAT; break; }
                if (t2 == 0x00)
                    break;
                if (t2 == 0x09) {
                    for (uint32_t i = 0; i < s->num_pack; i++)
                        s->pack_sizes[i] = rd_num(r);
                } else if (t2 == 0x0A) {
                    uint32_t *c = (uint32_t *)calloc(n ? n : 1, 4);
                    uint8_t *d = (uint8_t *)calloc(n ? n : 1, 1);
                    if (!c || !d) { free(c); free(d); rc = SZ_ERR_NOMEM; break; }
                    rd_digests(r, s->num_pack, c, d);
                    free(c);
                    free(d);
                } else {
                    rc = SZ_ERR_UNSUPPORTED;
                    break;
                }
            }
            if (rc != SZ_OK)
                break;
        } else if (t == 0x07) {                             /* UnpackInfo */
            if (rd_u8(r) != 0x0B) { rc = SZ_ERR_FORMAT; break; }
            uint64_t n = rd_num(r);
            if (n > MAX_FILES || rd_u8(r) != 0) { rc = SZ_ERR_FORMAT; break; }
            s->num_folders = (uint32_t)n;
            s->folders = (SzFolder *)calloc(n ? n : 1, sizeof(SzFolder));
            folder_crc = (uint32_t *)calloc(n ? n : 1, 4);
            folder_crc_defined = (uint8_t *)calloc(n ? n : 1, 1);
            if (!s->folders || !folder_crc || !folder_crc_defined) { rc = SZ_ERR_NOMEM; break; }
            for (uint32_t i = 0; i < s->num_folders && rc == SZ_OK; i++)
                rc = parse_folder(r, &s->folders[i]);
            if (rc != SZ_OK)
                break;
            if (rd_u8(r) != 0x0C) { rc = SZ_ERR_FORMAT; break; }
            for (uint32_t i = 0; i < s->num_folders; i++) {
                SzFolder *f = &s->folders[i];
                uint32_t outs = 0;
                for (uint32_t c = 0; c < f->num_coders; c++)
                    outs += f->coders[c].num_out;
                if (outs > MAX_CODERS) { rc = SZ_ERR_UNSUPPORTED; break; }
                for (uint32_t o = 0; o < outs; o++)
                    f->unpack[o] = rd_num(r);
            }
            if (rc != SZ_OK)
                break;
            for (;;) {
                uint8_t t2 = rd_u8(r);
                if (r->err) { rc = SZ_ERR_FORMAT; break; }
                if (t2 == 0x00)
                    break;
                if (t2 == 0x0A)
                    rd_digests(r, s->num_folders, folder_crc, folder_crc_defined);
                else { rc = SZ_ERR_UNSUPPORTED; break; }
            }
            if (rc != SZ_OK)
                break;
            for (uint32_t i = 0; i < s->num_folders; i++) {
                s->folders[i].crc = folder_crc[i];
                s->folders[i].crc_defined = folder_crc_defined[i];
                s->folders[i].num_sub = 1;
            }
        } else if (t == 0x08) {                             /* SubStreamsInfo */
            have_substreams = 1;
            for (;;) {
                uint8_t t2 = rd_u8(r);
                if (r->err) { rc = SZ_ERR_FORMAT; break; }
                if (t2 == 0x00)
                    break;
                if (t2 == 0x0D) {
                    for (uint32_t i = 0; i < s->num_folders; i++) {
                        uint64_t v = rd_num(r);
                        if (v > MAX_FILES) { rc = SZ_ERR_FORMAT; break; }
                        s->folders[i].num_sub = (uint32_t)v;
                    }
                } else if (t2 == 0x09 || t2 == 0x0A) {
                    if (t2 == 0x0A && !sizes_read) {       /* no sizes: every folder with one file has its whole size */
                        if (!s->sub_sizes) {
                            uint64_t tot = 0;
                            for (uint32_t i = 0; i < s->num_folders; i++) tot += s->folders[i].num_sub;
                            s->num_sub = (uint32_t)tot;
                            s->sub_sizes = (uint64_t *)calloc(tot ? tot : 1, 8);
                            s->sub_crc = (uint32_t *)calloc(tot ? tot : 1, 4);
                            s->sub_crc_defined = (uint8_t *)calloc(tot ? tot : 1, 1);
                            if (!s->sub_sizes || !s->sub_crc || !s->sub_crc_defined) { rc = SZ_ERR_NOMEM; break; }
                        }
                        uint32_t kk = 0;
                        for (uint32_t i = 0; i < s->num_folders; i++) {
                            SzFolder *f = &s->folders[i];
                            if (f->num_sub == 1) s->sub_sizes[kk++] = f->unpack[f->main_out];
                            else if (f->num_sub) { rc = SZ_ERR_FORMAT; break; }
                        }
                        if (rc != SZ_OK) break;
                        sizes_read = 1;
                    }
                    uint64_t total = 0;
                    for (uint32_t i = 0; i < s->num_folders; i++)
                        total += s->folders[i].num_sub;
                    if (total > MAX_FILES) { rc = SZ_ERR_FORMAT; break; }
                    if (!s->sub_sizes) {
                        s->num_sub = (uint32_t)total;
                        s->sub_sizes = (uint64_t *)calloc(total ? total : 1, 8);
                        s->sub_crc = (uint32_t *)calloc(total ? total : 1, 4);
                        s->sub_crc_defined = (uint8_t *)calloc(total ? total : 1, 1);
                        if (!s->sub_sizes || !s->sub_crc || !s->sub_crc_defined) { rc = SZ_ERR_NOMEM; break; }
                    }
                    if (t2 == 0x09) {
                        sizes_read = 1;
                        uint32_t k = 0;
                        for (uint32_t i = 0; i < s->num_folders; i++) {
                            SzFolder *f = &s->folders[i];
                            uint64_t sum = 0;
                            for (uint32_t j = 0; j + 1 < f->num_sub; j++) {
                                s->sub_sizes[k] = rd_num(r);
                                sum += s->sub_sizes[k++];
                            }
                            if (f->num_sub) {
                                uint64_t whole = f->unpack[f->main_out];
                                if (sum > whole) { rc = SZ_ERR_FORMAT; break; }
                                s->sub_sizes[k++] = whole - sum;
                            }
                        }
                    } else {
                        /* digests for the files whose CRC the folder doesn't already give */
                        uint32_t need = 0;
                        for (uint32_t i = 0; i < s->num_folders; i++)
                            if (s->folders[i].num_sub != 1 || !s->folders[i].crc_defined)
                                need += s->folders[i].num_sub;
                        uint32_t *c = (uint32_t *)calloc(need ? need : 1, 4);
                        uint8_t *d = (uint8_t *)calloc(need ? need : 1, 1);
                        if (!c || !d) { free(c); free(d); rc = SZ_ERR_NOMEM; break; }
                        rd_digests(r, need, c, d);
                        uint32_t k = 0, u = 0;
                        for (uint32_t i = 0; i < s->num_folders; i++) {
                            SzFolder *f = &s->folders[i];
                            if (f->num_sub == 1 && f->crc_defined) {
                                s->sub_crc[k] = f->crc;
                                s->sub_crc_defined[k++] = 1;
                            } else {
                                for (uint32_t j = 0; j < f->num_sub; j++, k++, u++) {
                                    s->sub_crc[k] = c[u];
                                    s->sub_crc_defined[k] = d[u];
                                }
                            }
                        }
                        free(c);
                        free(d);
                    }
                } else {
                    rc = SZ_ERR_UNSUPPORTED;
                    break;
                }
            }
            if (rc != SZ_OK)
                break;
        } else {
            rc = SZ_ERR_UNSUPPORTED;
            break;
        }
    }
    if (rc == SZ_OK && r->err)
        rc = SZ_ERR_FORMAT;

    /* with no SubStreamsInfo, or a part of it missing, every folder is one file */
    if (rc == SZ_OK && s->num_folders) {
        uint32_t total = 0;
        for (uint32_t i = 0; i < s->num_folders; i++)
            total += s->folders[i].num_sub;
        if (!s->sub_sizes) {
            s->num_sub = total;
            s->sub_sizes = (uint64_t *)calloc(total ? total : 1, 8);
            s->sub_crc = (uint32_t *)calloc(total ? total : 1, 4);
            s->sub_crc_defined = (uint8_t *)calloc(total ? total : 1, 1);
            if (!s->sub_sizes || !s->sub_crc || !s->sub_crc_defined) {
                rc = SZ_ERR_NOMEM;
            } else {
                uint32_t k = 0;
                for (uint32_t i = 0; i < s->num_folders; i++) {
                    SzFolder *f = &s->folders[i];
                    uint64_t whole = f->unpack[f->main_out];
                    if (f->num_sub == 1) {
                        s->sub_sizes[k] = whole;
                        s->sub_crc[k] = f->crc;
                        s->sub_crc_defined[k] = (uint8_t)f->crc_defined;
                        k++;
                    } else if (f->num_sub) {
                        rc = SZ_ERR_FORMAT;
                    }
                }
            }
        } else if (!have_substreams) {
            rc = SZ_ERR_FORMAT;
        }
    }
    /* where each folder's packed bytes start */
    if (rc == SZ_OK) {
        uint32_t p = 0;
        uint64_t off = s->pack_pos;
        for (uint32_t i = 0; i < s->num_folders; i++) {
            SzFolder *f = &s->folders[i];
            f->pack_offset = off;
            for (uint32_t k = 0; k < f->num_packed; k++) {
                if (p >= s->num_pack) { rc = SZ_ERR_FORMAT; break; }
                f->pack_size[k] = s->pack_sizes[p];
                off += s->pack_sizes[p++];
            }
            if (rc != SZ_OK)
                break;
        }
    }
    free(folder_crc);
    free(folder_crc_defined);
    return rc;
}

/* ------------------------------------------------------------ 7z encryption (06 F1 07 01) */

typedef struct {
    LzStage base;
    LzStage *src;
    AesDec aes;
    uint8_t iv[16];
    uint8_t pend[4096];
    uint32_t pend_len, pend_pos;
    int src_done;
} AesStage;

static int aes_read(LzStage *s, uint8_t *buf, uint32_t n, uint32_t *got)
{
    AesStage *a = (AesStage *)s;
    *got = 0;
    while (*got < n) {
        if (a->pend_pos < a->pend_len) {
            uint32_t k = a->pend_len - a->pend_pos;
            if (k > n - *got) k = n - *got;
            memcpy(buf + *got, a->pend + a->pend_pos, k);
            a->pend_pos += k;
            *got += k;
            continue;
        }
        if (a->src_done)
            return LZ_EOF;
        uint32_t g = 0;
        uint8_t tmp[4096];
        int r = a->src->read(a->src, tmp, sizeof tmp, &g);
        if (r < 0)
            return r;
        if (r == LZ_EOF)
            a->src_done = 1;
        g &= ~15u;                             /* whole blocks only */
        if (g) {
            aes_cbc_decrypt(&a->aes, a->iv, tmp, g / 16);
            memcpy(a->pend, tmp, g);
            a->pend_len = g;
            a->pend_pos = 0;
        }
    }
    return LZ_OK;
}

static void aes_destroy(LzStage *s)
{
    AesStage *a = (AesStage *)s;
    if (a->src)
        a->src->destroy(a->src);
    free(a);
}

/* UTF-8 to UTF-16LE: 7-Zip hashes the password this way. */
static int utf8_to_utf16le(const char *in, uint8_t *out, size_t cap)
{
    size_t o = 0;
    const unsigned char *p = (const unsigned char *)in;
    while (*p) {
        uint32_t c;
        if (*p < 0x80) { c = *p++; }
        else if ((*p & 0xE0) == 0xC0 && p[1]) { c = ((*p & 0x1F) << 6) | (p[1] & 0x3F); p += 2; }
        else if ((*p & 0xF0) == 0xE0 && p[1] && p[2]) { c = ((*p & 0x0F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F); p += 3; }
        else if ((*p & 0xF8) == 0xF0 && p[1] && p[2] && p[3]) {
            c = ((*p & 0x07) << 18) | ((p[1] & 0x3F) << 12) | ((p[2] & 0x3F) << 6) | (p[3] & 0x3F); p += 4;
        } else { p++; continue; }
        if (c >= 0x10000) {
            uint32_t v = c - 0x10000, hi = 0xD800 + (v >> 10), lo = 0xDC00 + (v & 0x3FF);
            if (o + 4 > cap) break;
            out[o++] = (uint8_t)hi; out[o++] = (uint8_t)(hi >> 8);
            out[o++] = (uint8_t)lo; out[o++] = (uint8_t)(lo >> 8);
        } else {
            if (o + 2 > cap) break;
            out[o++] = (uint8_t)c; out[o++] = (uint8_t)(c >> 8);
        }
    }
    return (int)o;
}

/* 7z's key: SHA-256 over (salt, password UTF-16LE, 8-byte little-endian counter), 2^power times. */
static int aes_key(const SzCoder *c, const char *password, uint8_t key[32], uint8_t iv[16])
{
    if (c->props_len < 2)
        return SZ_ERR_FORMAT;
    uint32_t power = c->props[0] & 0x3F;
    if (power == 0x3F)
        return SZ_ERR_UNSUPPORTED;
    uint32_t salt_len = ((c->props[0] >> 7) & 1) + (c->props[1] >> 4);
    uint32_t iv_len = ((c->props[0] >> 6) & 1) + (c->props[1] & 0x0F);
    if (2u + salt_len + iv_len > c->props_len || iv_len > 16)
        return SZ_ERR_FORMAT;
    const uint8_t *salt = c->props + 2;
    memset(iv, 0, 16);
    memcpy(iv, c->props + 2 + salt_len, iv_len);
    uint8_t pw[512];
    int pwlen = utf8_to_utf16le(password, pw, sizeof pw);
    Sha256 sh;
    sha256_init(&sh);
    uint64_t cycles = (uint64_t)1 << power;
    for (uint64_t i = 0; i < cycles; i++) {
        uint8_t counter[8];
        for (int k = 0; k < 8; k++) counter[k] = (uint8_t)(i >> (8 * k));
        sha256_update(&sh, salt, salt_len);
        sha256_update(&sh, pw, (size_t)pwlen);
        sha256_update(&sh, counter, 8);
    }
    sha256_final(&sh, key);
    return SZ_OK;
}

/* ------------------------------------------------------------ decoding a folder */

static void detail_method(SzArchive *a, const SzCoder *c)
{
    char hex[24] = "";
    for (uint32_t i = 0; i < c->id_len && i < 8; i++)
        snprintf(hex + 2 * i, 4, "%02X", c->id[i]);
    snprintf(a->detail, sizeof a->detail, "method %s", hex[0] ? hex : "?");
}

static int id_is(const SzCoder *c, const char *bytes, uint32_t n)
{
    return c->id_len == n && memcmp(c->id, bytes, n) == 0;
}

/* Builds the chain of decoders for a folder: the packed bytes go through its coders, in order. */
static LzStage *build_stages(SzArchive *a, const SzFolder *f, int *err)
{
    if (f->num_packed != 1) {
        *err = SZ_ERR_UNSUPPORTED;
        snprintf(a->detail, sizeof a->detail, "more than one packed stream");
        return NULL;
    }
    /* follow the binding from the folder's result back to the coder that reads the packed bytes */
    uint32_t order[MAX_CODERS], n = 0, cur = f->main_out;
    for (;;) {
        if (n >= f->num_coders || f->coders[cur].num_in != 1 || f->coders[cur].num_out != 1) {
            *err = SZ_ERR_UNSUPPORTED;
            snprintf(a->detail, sizeof a->detail, "a coder with several inputs (BCJ2)");
            return NULL;
        }
        order[n++] = cur;
        int found = 0;
        for (uint32_t b = 0; b < f->num_bind; b++) {
            if (f->bind_in[b] == cur) {
                cur = f->bind_out[b];
                found = 1;
                break;
            }
        }
        if (!found)
            break;
    }
    *err = SZ_OK;
    LzStage *stage = NULL;
    for (int i = (int)n - 1; i >= 0; i--) {              /* the coder next to the packed bytes first */
        const SzCoder *c = &f->coders[order[i]];
        uint64_t out_size = f->unpack[order[i]];
        LzStage *next = NULL;
        if (i == (int)n - 1 && id_is(c, "\x06\xF1\x07\x01", 4)) {
            /* encrypted: packed bytes go through AES, and the next coder reads the result */
            if (!a->has_password) {
                *err = SZ_ERR_ENCRYPTED;
                snprintf(a->detail, sizeof a->detail, "the archive needs a password");
                if (stage) stage->destroy(stage);
                return NULL;
            }
            uint8_t key[32], iv[16];
            int krc = aes_key(c, a->password, key, iv);
            if (krc != SZ_OK) {
                *err = krc;
                if (stage) stage->destroy(stage);
                return NULL;
            }
            AesStage *as = (AesStage *)calloc(1, sizeof *as);
            LzStage *raw = lz_copy_stage(a->src.read, a->src.ctx, (uint64_t)SIGNATURE_HEADER + f->pack_offset, f->pack_size[0]);
            if (!as || !raw) {
                free(as);
                if (raw) raw->destroy(raw);
                *err = SZ_ERR_NOMEM;
                return NULL;
            }
            aes256_init_decrypt(&as->aes, key);
            memcpy(as->iv, iv, 16);
            as->src = raw;
            as->base.read = aes_read;
            as->base.destroy = aes_destroy;
            stage = &as->base;
            continue;
        }
        if (i == (int)n - 1) {
            const uint64_t at = (uint64_t)SIGNATURE_HEADER + f->pack_offset;
            if (id_is(c, "\x00", 1))
                next = lz_copy_stage(a->src.read, a->src.ctx, at, f->pack_size[0]);
            else if (id_is(c, "\x03\x01\x01", 3))
                next = lz_lzma_stage(a->src.read, a->src.ctx, at, f->pack_size[0], c->props, c->props_len, out_size, MAX_DICT);
            else if (id_is(c, "\x21", 1))
                next = lz_lzma2_stage(a->src.read, a->src.ctx, at, f->pack_size[0], c->props, c->props_len, out_size, MAX_DICT);
            else if (id_is(c, "\x06\xF1\x07\x01", 4)) {
                *err = SZ_ERR_ENCRYPTED;
                snprintf(a->detail, sizeof a->detail, "the archive is encrypted");
                return NULL;
            } else {
                *err = SZ_ERR_UNSUPPORTED;
                detail_method(a, c);
                return NULL;
            }
            if (!next) {
                int e = lz_last_error();
                *err = e == LZ_ERR_NOMEM ? SZ_ERR_NOMEM : SZ_ERR_UNSUPPORTED;
                if (e != LZ_ERR_NOMEM)
                    snprintf(a->detail, sizeof a->detail, "the dictionary is too big for the console (limit %u MB)", MAX_DICT >> 20);
                return NULL;
            }
        } else if (id_is(c, "\x03\x01\x01", 3)) {
            /* LZMA after another coder (encryption): reads that coder's output */
            next = lz_lzma_stage_on(stage, f->unpack[order[i + 1]], c->props, c->props_len, out_size, MAX_DICT);
            if (!next) { *err = lz_last_error() == LZ_ERR_NOMEM ? SZ_ERR_NOMEM : SZ_ERR_UNSUPPORTED; stage->destroy(stage); return NULL; }
        } else if (id_is(c, "\x21", 1)) {
            next = lz_lzma2_stage_on(stage, f->unpack[order[i + 1]], c->props, c->props_len, out_size, MAX_DICT);
            if (!next) { *err = lz_last_error() == LZ_ERR_NOMEM ? SZ_ERR_NOMEM : SZ_ERR_UNSUPPORTED; stage->destroy(stage); return NULL; }
        } else if (id_is(c, "\x03\x03\x01\x03", 4) || id_is(c, "\x04", 1)) {
            next = lz_bcj_x86_stage(stage);
        } else if (id_is(c, "\x03", 1)) {
            next = lz_delta_stage(stage, c->props_len ? (uint32_t)c->props[0] + 1 : 1);
        } else {
            *err = SZ_ERR_UNSUPPORTED;
            detail_method(a, c);
            stage->destroy(stage);
            return NULL;
        }
        if (!next) {
            if (stage)
                stage->destroy(stage);
            *err = SZ_ERR_NOMEM;
            return NULL;
        }
        stage = next;
    }
    return stage;
}

/* Reads the whole result of a folder into memory: used for compressed headers. */
static int decode_folder_to_memory(SzArchive *a, const SzFolder *f, uint8_t **out, uint64_t *out_size)
{
    uint64_t size = f->unpack[f->main_out];
    if (size > MAX_HEADER)
        return SZ_ERR_UNSUPPORTED;
    int err;
    LzStage *st = build_stages(a, f, &err);
    if (!st)
        return err;
    uint8_t *buf = (uint8_t *)malloc(size ? (size_t)size : 1);
    if (!buf) {
        st->destroy(st);
        return SZ_ERR_NOMEM;
    }
    uint64_t have = 0;
    int rc = SZ_OK;
    while (have < size) {
        uint32_t want = size - have > 65536 ? 65536 : (uint32_t)(size - have), got = 0;
        int r = st->read(st, buf + have, want, &got);
        have += got;
        if (r < 0) { rc = SZ_ERR_DATA; break; }
        if (r == LZ_EOF && have < size) { rc = SZ_ERR_DATA; break; }
        if (r == LZ_EOF)
            break;
    }
    st->destroy(st);
    if (rc == SZ_OK && f->crc_defined && zc_crc32(0, buf, (uint32_t)size) != f->crc)
        rc = SZ_ERR_CRC;
    if (rc != SZ_OK) {
        free(buf);
        return rc;
    }
    *out = buf;
    *out_size = size;
    return SZ_OK;
}

/* ------------------------------------------------------------ the file list */

static int utf16_to_utf8(const uint8_t *p, uint32_t units, char *out, size_t cap)
{
    size_t o = 0;
    for (uint32_t i = 0; i < units; i++) {
        uint32_t c = p[2 * i] | ((uint32_t)p[2 * i + 1] << 8);
        if (c >= 0xD800 && c < 0xDC00 && i + 1 < units) {
            uint32_t d = p[2 * i + 2] | ((uint32_t)p[2 * i + 3] << 8);
            if (d >= 0xDC00 && d < 0xE000) {
                c = 0x10000 + ((c - 0xD800) << 10) + (d - 0xDC00);
                i++;
            }
        }
        char tmp[4];
        int n;
        if (c < 0x80) { tmp[0] = (char)c; n = 1; }
        else if (c < 0x800) { tmp[0] = (char)(0xC0 | (c >> 6)); tmp[1] = (char)(0x80 | (c & 0x3F)); n = 2; }
        else if (c < 0x10000) { tmp[0] = (char)(0xE0 | (c >> 12)); tmp[1] = (char)(0x80 | ((c >> 6) & 0x3F)); tmp[2] = (char)(0x80 | (c & 0x3F)); n = 3; }
        else { tmp[0] = (char)(0xF0 | (c >> 18)); tmp[1] = (char)(0x80 | ((c >> 12) & 0x3F)); tmp[2] = (char)(0x80 | ((c >> 6) & 0x3F)); tmp[3] = (char)(0x80 | (c & 0x3F)); n = 4; }
        if (o + (size_t)n + 1 > cap)
            break;
        memcpy(out + o, tmp, (size_t)n);
        o += (size_t)n;
    }
    out[o] = 0;
    return (int)o;
}

static int parse_files(SzArchive *a, Rd *r, const Streams *s)
{
    uint64_t nf = rd_num(r);
    if (nf > MAX_FILES)
        return SZ_ERR_FORMAT;
    uint32_t n = (uint32_t)nf;
    a->file_count = n;
    a->files = (SzFile *)calloc(n ? n : 1, sizeof(SzFile));
    uint8_t *empty_stream = (uint8_t *)calloc(n ? n : 1, 1);
    uint8_t *empty_file = (uint8_t *)calloc(n ? n : 1, 1);
    const uint8_t *names = NULL;
    uint64_t names_size = 0;
    int rc = SZ_OK;
    if (!a->files || !empty_stream || !empty_file) {
        rc = SZ_ERR_NOMEM;
        goto done;
    }
    uint32_t empties = 0;
    for (;;) {
        uint8_t t = rd_u8(r);
        if (r->err) { rc = SZ_ERR_FORMAT; goto done; }
        if (t == 0x00)
            break;
        uint64_t size = rd_num(r);
        const uint8_t *body = rd_bytes(r, size);
        if (!body) { rc = SZ_ERR_FORMAT; goto done; }
        Rd b = { body, body + size, 0 };
        if (t == 0x0E) {
            rd_bits(&b, empty_stream, n);
            for (uint32_t i = 0; i < n; i++)
                empties += empty_stream[i];
        } else if (t == 0x0F) {
            if (empties) {
                uint8_t *tmp = (uint8_t *)calloc(empties, 1);
                if (!tmp) { rc = SZ_ERR_NOMEM; goto done; }
                rd_bits(&b, tmp, empties);
                uint32_t k = 0;
                for (uint32_t i = 0; i < n; i++)
                    if (empty_stream[i])
                        empty_file[i] = tmp[k++];
                free(tmp);
            }
        } else if (t == 0x11) {
            if (rd_u8(&b) != 0) { rc = SZ_ERR_UNSUPPORTED; goto done; }
            names = b.p;
            names_size = (uint64_t)(b.end - b.p);
        }
        /* every other property (times, attributes, anti, padding) is skipped */
    }
    if (!names) { rc = SZ_ERR_FORMAT; goto done; }

    a->name_pool = (char *)malloc((size_t)names_size * 2 + 8 * (size_t)n + 16);
    if (!a->name_pool) { rc = SZ_ERR_NOMEM; goto done; }
    size_t pool_used = 0;
    const uint8_t *np = names, *nend = names + names_size;
    uint32_t sub = 0, folder = 0, in_folder = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t units = 0;
        while (np + 2 * (size_t)units + 1 < nend && !(np[2 * units] == 0 && np[2 * units + 1] == 0))
            units++;
        if (np + 2 * (size_t)units + 1 >= nend) { rc = SZ_ERR_FORMAT; goto done; }
        SzFile *f = &a->files[i];
        f->name = a->name_pool + pool_used;
        pool_used += (size_t)utf16_to_utf8(np, units, a->name_pool + pool_used, units * 3 + 4) + 1;
        np += 2 * (size_t)units + 2;
        f->is_dir = empty_stream[i] && !empty_file[i];
        f->has_stream = !empty_stream[i];
        if (f->has_stream) {
            while (folder < s->num_folders && in_folder >= s->folders[folder].num_sub) {
                folder++;
                in_folder = 0;
            }
            if (folder >= s->num_folders || sub >= s->num_sub) { rc = SZ_ERR_FORMAT; goto done; }
            f->size = s->sub_sizes[sub];
            f->crc = s->sub_crc[sub];
            f->crc_defined = s->sub_crc_defined[sub];
            f->folder = folder;
            sub++;
            in_folder++;
            a->total_size += f->size;
        }
    }
done:
    free(empty_stream);
    free(empty_file);
    return rc;
}

/* ------------------------------------------------------------ opening */

static int parse_header(SzArchive *a, const uint8_t *data, uint64_t size)
{
    Rd r = { data, data + size, 0 };
    if (rd_u8(&r) != 0x01)
        return SZ_ERR_FORMAT;
    Streams s;
    memset(&s, 0, sizeof s);
    int rc = SZ_OK;
    for (;;) {
        uint8_t t = rd_u8(&r);
        if (r.err) { rc = SZ_ERR_FORMAT; break; }
        if (t == 0x00)
            break;
        if (t == 0x02) {                                    /* ArchiveProperties: skip */
            for (;;) {
                uint8_t pt = rd_u8(&r);
                if (r.err || pt == 0)
                    break;
                rd_bytes(&r, rd_num(&r));
            }
        } else if (t == 0x03) {                             /* AdditionalStreamsInfo: not used by 7-Zip */
            rc = SZ_ERR_UNSUPPORTED;
            break;
        } else if (t == 0x04) {
            streams_free(&s);
            rc = parse_streams(&r, &s);
            if (rc != SZ_OK)
                break;
        } else if (t == 0x05) {
            rc = parse_files(a, &r, &s);
            break;
        } else {
            rc = SZ_ERR_UNSUPPORTED;
            break;
        }
    }
    if (rc == SZ_OK) {
        a->folder_count = s.num_folders;
        a->folders = s.folders;
        a->pack_sizes = s.pack_sizes;
        a->pack_pos = s.pack_pos;
        s.folders = NULL;
        s.pack_sizes = NULL;
    }
    streams_free(&s);
    return rc;
}

int sz_open(SzArchive *a, const zc_source *src)
{
    return sz_open_pw(a, src, NULL);
}

void sz_close(SzArchive *a)
{
    free(a->files);
    free(a->name_pool);
    free(a->folders);
    free(a->pack_sizes);
    memset(a, 0, sizeof *a);
}

int sz_open_pw(SzArchive *a, const zc_source *src, const char *password)
{
    memset(a, 0, sizeof *a);
    a->src = *src;
    if (password) {
        snprintf(a->password, sizeof a->password, "%s", password);
        a->has_password = 1;
    }
    uint8_t h[SIGNATURE_HEADER];
    if (src->size < SIGNATURE_HEADER || src->read(src->ctx, 0, h, SIGNATURE_HEADER) != 0)
        return SZ_ERR_FORMAT;
    static const uint8_t sig[6] = { '7', 'z', 0xBC, 0xAF, 0x27, 0x1C };
    if (memcmp(h, sig, 6) != 0)
        return SZ_ERR_FORMAT;
    uint32_t start_crc = h[8] | ((uint32_t)h[9] << 8) | ((uint32_t)h[10] << 16) | ((uint32_t)h[11] << 24);
    if (zc_crc32(0, h + 12, 20) != start_crc)
        return SZ_ERR_FORMAT;
    uint64_t off = 0, size = 0;
    for (int i = 0; i < 8; i++) {
        off |= (uint64_t)h[12 + i] << (8 * i);
        size |= (uint64_t)h[20 + i] << (8 * i);
    }
    uint32_t hdr_crc = h[28] | ((uint32_t)h[29] << 8) | ((uint32_t)h[30] << 16) | ((uint32_t)h[31] << 24);
    if (size == 0) {                                        /* an archive with nothing in it */
        return SZ_OK;
    }
    if (size > MAX_HEADER || SIGNATURE_HEADER + off + size > src->size)
        return SZ_ERR_FORMAT;
    uint8_t *hdr = (uint8_t *)malloc((size_t)size);
    if (!hdr)
        return SZ_ERR_NOMEM;
    if (src->read(src->ctx, SIGNATURE_HEADER + off, hdr, (uint32_t)size) != 0) {
        free(hdr);
        return SZ_ERR_IO;
    }
    if (zc_crc32(0, hdr, (uint32_t)size) != hdr_crc) {
        free(hdr);
        return SZ_ERR_FORMAT;
    }
    uint64_t hsize = size;
    int rc = SZ_OK;
    for (int depth = 0; depth < 4 && hdr[0] == 0x17; depth++) {      /* a header packed like any other file */
        Rd r = { hdr + 1, hdr + hsize, 0 };
        Streams s;
        rc = parse_streams(&r, &s);
        if (rc == SZ_OK && s.num_folders != 1)
            rc = SZ_ERR_FORMAT;
        uint8_t *next = NULL;
        uint64_t next_size = 0;
        if (rc == SZ_OK)
            rc = decode_folder_to_memory(a, &s.folders[0], &next, &next_size);
        streams_free(&s);
        free(hdr);
        hdr = NULL;
        if (rc != SZ_OK)
            return rc;
        hdr = next;
        hsize = next_size;
        if (hsize == 0)
            break;
    }
    rc = hsize ? parse_header(a, hdr, hsize) : SZ_OK;
    free(hdr);
    if (rc != SZ_OK)
        sz_close(a);
    return rc;
}

/* ------------------------------------------------------------ extracting */

const char *sz_strerror(int code)
{
    switch (code) {
    case SZ_OK: return "ok";
    case SZ_ERR_IO: return "read error";
    case SZ_ERR_FORMAT: return "not a valid 7z file";
    case SZ_ERR_UNSUPPORTED: return "unsupported 7z feature";
    case SZ_ERR_CRC: return "CRC mismatch (file is corrupt)";
    case SZ_ERR_DATA: return "corrupt compressed data";
    case SZ_ERR_SINK: return "write error";
    case SZ_ERR_NOMEM: return "out of memory";
    case SZ_ERR_ENCRYPTED: return "the archive needs a password";
    case SZ_ERR_CANCEL: return "cancelled";
    }
    return "unknown error";
}

int sz_extract(SzArchive *a, const SzSink *sink, void *ctx, const volatile int *cancel)
{
    LzStage *stage = NULL;
    uint32_t open_folder = (uint32_t)-1;
    int folder_err = SZ_OK;
    uint8_t *buf = (uint8_t *)malloc(65536);
    if (!buf)
        return SZ_ERR_NOMEM;
    int result = SZ_OK;

    for (uint32_t i = 0; i < a->file_count && result == SZ_OK; i++) {
        const SzFile *f = &a->files[i];
        if (cancel && *cancel) {
            result = SZ_ERR_CANCEL;
            break;
        }
        int skip = sink->begin ? sink->begin(ctx, f) : 0;
        if (!f->has_stream) {
            if (sink->end)
                sink->end(ctx, f, SZ_OK);
            continue;
        }
        if (f->folder != open_folder) {                    /* the next solid block */
            if (stage)
                stage->destroy(stage);
            stage = build_stages(a, &a->folders[f->folder], &folder_err);
            if (stage)
                folder_err = SZ_OK;
            open_folder = f->folder;
        }
        int status = folder_err;
        uint32_t crc = 0;
        uint64_t left = f->size;
        while (status == SZ_OK && left) {
            if (cancel && *cancel) {
                status = SZ_ERR_CANCEL;
                break;
            }
            uint32_t want = left > 65536 ? 65536 : (uint32_t)left, got = 0;
            int r = stage->read(stage, buf, want, &got);
            if (r < 0) { status = SZ_ERR_DATA; folder_err = SZ_ERR_DATA; break; }
            if (got) {
                crc = zc_crc32(crc, buf, got);
                if (!skip && sink->write && sink->write(ctx, buf, got) != 0)
                    skip = 1, status = SZ_ERR_SINK;
                left -= got;
            }
            if (r == LZ_EOF && left) { status = SZ_ERR_DATA; folder_err = SZ_ERR_DATA; break; }
        }
        if (status == SZ_OK && f->crc_defined && crc != f->crc)
            status = SZ_ERR_CRC;
        if (sink->end)
            sink->end(ctx, f, status);
        if (status == SZ_ERR_CANCEL)
            result = SZ_ERR_CANCEL;
    }
    if (stage)
        stage->destroy(stage);
    free(buf);
    return result;
}
