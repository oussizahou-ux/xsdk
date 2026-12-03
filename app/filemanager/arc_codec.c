#include "arc_codec.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define IO_CHUNK (64u * 1024u)
#define MAX_7Z_ENTRIES 8192u
#define MAX_STREAM_MEM (96u * 1024u * 1024u)

/* ------------------------------------------------------------ job helpers */

static int job_cancelled(FileJob *j)
{
    int c = 0;
    if (!j)
        return 0;
    pthread_mutex_lock(&j->lock);
    c = j->cancel;
    pthread_mutex_unlock(&j->lock);
    return c;
}

static void job_set_current(FileJob *j, const char *name)
{
    if (!j || !name)
        return;
    pthread_mutex_lock(&j->lock);
    strncpy(j->current, name, sizeof j->current - 1);
    j->current[sizeof j->current - 1] = 0;
    pthread_mutex_unlock(&j->lock);
}

static void job_note_error(FileJob *j, const char *what, const char *path)
{
    if (!j)
        return;
    pthread_mutex_lock(&j->lock);
    j->errors++;
    snprintf(j->detail, sizeof j->detail, "%s: %s", what ? what : "error", path ? path : "");
    pthread_mutex_unlock(&j->lock);
}

static void job_add_progress(FileJob *j, uint64_t bytes, uint64_t *carry)
{
    if (!j || !carry)
        return;
    *carry += bytes;
    uint32_t kb = (uint32_t)(*carry >> 10);
    if (kb) {
        *carry &= 1023u;
        pthread_mutex_lock(&j->lock);
        j->done_kb += kb;
        pthread_mutex_unlock(&j->lock);
    }
}

static void job_inc_files_done(FileJob *j)
{
    if (!j)
        return;
    pthread_mutex_lock(&j->lock);
    j->files_done++;
    pthread_mutex_unlock(&j->lock);
}

/* ------------------------------------------------------------ path helpers */

static const char *arc_base_name(const char *path)
{
    const char *b = path ? path : "";
    for (const char *p = b; *p; p++) {
        if ((*p == '/' || *p == '\\' || *p == ':') && p[1])
            b = p + 1;
    }
    return b;
}

static int path_join_safe(char *out, size_t cap, const char *dir, const char *name)
{
    size_t n = strlen(dir);
    const char *sep = "";
    if (n && dir[n - 1] != '/' && dir[n - 1] != '\\')
        sep = "/";
    int w = snprintf(out, cap, "%s%s%s", dir, sep, name);
    return (w < 0 || (size_t)w >= cap) ? FO_ERR_PATH : FO_OK;
}

static int path_is_fatx_local(const char *path)
{
    return strncasecmp(path, "hdd:", 4) == 0 ||
           strncasecmp(path, "mu", 2) == 0 ||
           strncasecmp(path, "\\Device\\Harddisk", 15) == 0;
}

static void fatx_sanitize_local(char *name)
{
    static const char ok_punct[] = "!#$%&'()-.@[]^_`{}~ +,;=";
    for (char *p = name; *p; p++) {
        unsigned char c = (unsigned char)*p;
        if (!(isalnum(c) && c < 128) && !strchr(ok_punct, c))
            *p = '_';
    }
    size_t n = strlen(name);
    if (n > 42) {
        const char *dot = strrchr(name, '.');
        size_t ext = (dot && strlen(dot) <= 8) ? strlen(dot) : 0;
        size_t keep = 42 - ext;
        memmove(name + keep, name + n - ext, ext + 1);
        if (!ext)
            name[42] = 0;
    }
}

static int build_entry_target(char *out, size_t cap, const char *dest, const char *entry_name)
{
    int fatx = path_is_fatx_local(dest);
    char norm[512];
    if (strlen(entry_name) >= sizeof norm)
        return FO_ERR_PATH;
    strcpy(norm, entry_name);
    for (char *p = norm; *p; p++) {
        if (*p == '\\')
            *p = '/';
    }

    char path[FO_PATH];
    if (strlen(dest) >= sizeof path)
        return FO_ERR_PATH;
    strcpy(path, dest);

    char *tok = norm;
    while (*tok) {
        char *slash = strchr(tok, '/');
        char comp[FO_NAME];
        size_t len = slash ? (size_t)(slash - tok) : strlen(tok);
        if (len >= sizeof comp)
            return FO_ERR_PATH;
        memcpy(comp, tok, len);
        comp[len] = 0;
        if (len > 0) {
            if (fatx)
                fatx_sanitize_local(comp);
            char next[FO_PATH];
            if (path_join_safe(next, sizeof next, path, comp) != FO_OK)
                return FO_ERR_PATH;
            strcpy(path, next);
        }
        if (!slash)
            break;
        tok = slash + 1;
    }

    if (strlen(path) >= cap)
        return FO_ERR_PATH;
    strcpy(out, path);
    return FO_OK;
}

static int prepare_target(FileJob *j, const char *dest_dir, const char *raw_name,
                          int is_dir, char *out_target, size_t cap)
{
    if (!raw_name || !raw_name[0])
        return FO_ERR_PATH;
    if (raw_name[0] == '/' || raw_name[0] == '\\') {
        job_note_error(j, "unsafe path skipped", raw_name);
        return FO_ERR_PATH;
    }
    for (const char *p = raw_name; *p; p++) {
        if (*p == ':' || (unsigned char)*p < 32) {
            job_note_error(j, "unsafe path skipped", raw_name);
            return FO_ERR_PATH;
        }
    }
    const char *cur = raw_name;
    while (*cur) {
        const char *q = cur;
        while (*q && *q != '/' && *q != '\\')
            q++;
        size_t clen = (size_t)(q - cur);
        if (clen == 2 && cur[0] == '.' && cur[1] == '.') {
            job_note_error(j, "unsafe path skipped", raw_name);
            return FO_ERR_PATH;
        }
        cur = *q ? q + 1 : q;
    }

    if (build_entry_target(out_target, cap, dest_dir, raw_name) != FO_OK) {
        job_note_error(j, "path too long", raw_name);
        return FO_ERR_PATH;
    }

    if (is_dir) {
        if (fo_mkdirs(out_target) != FO_OK) {
            job_note_error(j, "cannot create folder", out_target);
            return FO_ERR_IO;
        }
        return FO_OK;
    }

    char parent[FO_PATH];
    snprintf(parent, sizeof parent, "%s", out_target);
    char *slash = strrchr(parent, '/');
    if (slash) {
        *slash = 0;
        if (fo_mkdirs(parent) != FO_OK) {
            job_note_error(j, "cannot create folder", parent);
            return FO_ERR_IO;
        }
    }

    if (path_is_fatx_local(dest_dir) && fo_exists(out_target)) {
        char dirpart[FO_PATH], namepart[FO_NAME], alt[FO_PATH];
        snprintf(dirpart, sizeof dirpart, "%s", out_target);
        char *sp = strrchr(dirpart, '/');
        if (sp) {
            snprintf(namepart, sizeof namepart, "%s", sp + 1);
            *sp = 0;
        } else {
            snprintf(namepart, sizeof namepart, "%s", dirpart);
            dirpart[0] = 0;
        }
        char ext[16] = "";
        char *dot = strrchr(namepart, '.');
        if (dot && strlen(dot) <= 8) {
            snprintf(ext, sizeof ext, "%s", dot);
            *dot = 0;
        }
        if (strlen(namepart) > 30)
            namepart[30] = 0;
        for (int k = 1; k < 100; k++) {
            snprintf(alt, sizeof alt, "%.400s%s%.40s~%d%s",
                     dirpart, dirpart[0] ? "/" : "", namepart, k, ext);
            if (!fo_exists(alt)) {
                snprintf(out_target, cap, "%s", alt);
                break;
            }
        }
    }
    return FO_OK;
}

static uint32_t rd32_le(const uint8_t *p)
{
    return (uint32_t)p[0] |
           ((uint32_t)p[1] << 8) |
           ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static uint64_t rd64_le(const uint8_t *p)
{
    return (uint64_t)rd32_le(p) | ((uint64_t)rd32_le(p + 4) << 32);
}

static int read_exact_fd(int fd, uint64_t off, void *buf, size_t len)
{
    uint8_t *p = (uint8_t *)buf;
    while (len > 0) {
        size_t step = len > IO_CHUNK ? IO_CHUNK : len;
        ssize_t n = pread(fd, p, step, (off_t)off);
        if (n <= 0)
            return -1;
        p += (size_t)n;
        off += (uint64_t)n;
        len -= (size_t)n;
    }
    return 0;
}

static int write_buffer_to_file(FileJob *j, const char *out_path, const uint8_t *data,
                                size_t size, uint64_t *carry)
{
    int out_fd = open(out_path, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out_fd < 0) {
        job_note_error(j, "cannot create", out_path);
        return FO_ERR_IO;
    }

    size_t off = 0;
    while (off < size) {
        if (job_cancelled(j)) {
            close(out_fd);
            unlink(out_path);
            return FO_ERR_CANCEL;
        }
        size_t rem = size - off;
        size_t chunk = rem > IO_CHUNK ? IO_CHUNK : rem;
        size_t w_off = 0;
        while (w_off < chunk) {
            ssize_t w = write(out_fd, data + off + w_off, chunk - w_off);
            if (w <= 0) {
                job_note_error(j, "write error", out_path);
                close(out_fd);
                unlink(out_path);
                return FO_ERR_IO;
            }
            w_off += (size_t)w;
        }
        off += chunk;
        job_add_progress(j, (uint64_t)chunk, carry);
    }

    fsync(out_fd);
    close(out_fd);
    job_inc_files_done(j);
    return FO_OK;
}

/* ------------------------------------------------------------ LZMA range decoder */

typedef struct {
    const uint8_t *in;
    size_t in_pos;
    size_t in_len;
    uint32_t range;
    uint32_t code;
    int corrup;
} LzmaRc;

static void rc_init(LzmaRc *rc, const uint8_t *in, size_t in_len)
{
    rc->in = in;
    rc->in_pos = 0;
    rc->in_len = in_len;
    rc->range = 0xFFFFFFFFu;
    rc->code = 0;
    rc->corrup = 0;
    for (int i = 0; i < 5; i++) {
        uint8_t b = (rc->in_pos < rc->in_len) ? rc->in[rc->in_pos++] : 0;
        rc->code = (rc->code << 8) | b;
    }
}

static uint8_t rc_read_byte(LzmaRc *rc)
{
    if (rc->in_pos >= rc->in_len) {
        rc->corrup = 1;
        return 0;
    }
    return rc->in[rc->in_pos++];
}

static void rc_normalize(LzmaRc *rc)
{
    while (rc->range < (1u << 24)) {
        rc->code = (rc->code << 8) | rc_read_byte(rc);
        rc->range <<= 8;
    }
}

static uint32_t rc_decode_bit(LzmaRc *rc, uint16_t *prob)
{
    uint32_t bound = (rc->range >> 11) * (uint32_t)(*prob);
    if (rc->code < bound) {
        rc->range = bound;
        *prob = (uint16_t)(*prob + ((2048u - *prob) >> 5));
        rc_normalize(rc);
        return 0;
    } else {
        rc->range -= bound;
        rc->code -= bound;
        *prob = (uint16_t)(*prob - (*prob >> 5));
        rc_normalize(rc);
        return 1;
    }
}

static uint32_t rc_decode_direct_bits(LzmaRc *rc, int num_bits)
{
    uint32_t res = 0;
    for (int i = num_bits; i > 0; i--) {
        rc->range >>= 1;
        res <<= 1;
        if (rc->code >= rc->range) {
            rc->code -= rc->range;
            res |= 1u;
        }
        rc_normalize(rc);
    }
    return res;
}

static uint32_t rc_decode_bit_tree(LzmaRc *rc, uint16_t *probs, int num_bits)
{
    uint32_t m = 1;
    for (int i = 0; i < num_bits; i++) {
        uint32_t bit = rc_decode_bit(rc, &probs[m]);
        m = (m << 1) | bit;
    }
    return m - (1u << num_bits);
}

static uint32_t rc_decode_rev_bit_tree(LzmaRc *rc, uint16_t *probs, int num_bits)
{
    uint32_t m = 1;
    uint32_t symbol = 0;
    for (int i = 0; i < num_bits; i++) {
        uint32_t bit = rc_decode_bit(rc, &probs[m]);
        m = (m << 1) | bit;
        symbol |= (bit << i);
    }
    return symbol;
}

typedef struct {
    uint16_t choice;
    uint16_t choice2;
    uint16_t low_coder[16][8];
    uint16_t mid_coder[16][8];
    uint16_t high_coder[256];
} LzmaLenDec;

static void len_dec_init(LzmaLenDec *ld)
{
    for (size_t i = 0; i < sizeof(*ld) / sizeof(uint16_t); i++)
        ((uint16_t *)ld)[i] = 1024u;
}

static uint32_t decode_length(LzmaRc *rc, LzmaLenDec *ld, int pos_state)
{
    if (rc_decode_bit(rc, &ld->choice) == 0)
        return rc_decode_bit_tree(rc, ld->low_coder[pos_state], 3);
    if (rc_decode_bit(rc, &ld->choice2) == 0)
        return 8u + rc_decode_bit_tree(rc, ld->mid_coder[pos_state], 3);
    return 16u + rc_decode_bit_tree(rc, ld->high_coder, 8);
}

static int lzma_decode_stream(const uint8_t *props5, const uint8_t *in, size_t in_len,
                              uint8_t *out, size_t out_cap, int has_uncomp_size,
                              uint64_t expected_size, size_t *out_written)
{
    *out_written = 0;
    uint8_t d = props5[0];
    if (d >= 225u)
        return -1;
    uint32_t lc = d % 9u;
    uint32_t rem9 = d / 9u;
    uint32_t lp = rem9 % 5u;
    uint32_t pb = rem9 / 5u;
    if (lc + lp > 4u || pb > 4u)
        return -1;

    uint32_t lit_context_bits = lc;
    uint32_t lit_pos_state_bits = lp;
    uint32_t pos_state_mask = (1u << pb) - 1u;
    uint32_t lit_pos_mask = (1u << lit_pos_state_bits) - 1u;

    uint32_t num_lit_probs = 0x300u << (lit_context_bits + lit_pos_state_bits);
    size_t total_probs = 192u + 192u + 64u + 64u + 16u + 16u + (64u * 64u) + 114u + 16u + num_lit_probs;
    uint16_t *probs = (uint16_t *)malloc(total_probs * sizeof(uint16_t));
    if (!probs)
        return -1;
    for (size_t i = 0; i < total_probs; i++)
        probs[i] = 1024u;

    uint16_t *cur = probs;
    uint16_t *is_match = cur;        cur += 192u;
    uint16_t *is_rep = cur;          cur += 192u;
    uint16_t *is_rep0 = cur;         cur += 64u;
    uint16_t *is_rep0_long = cur;    cur += 64u;
    uint16_t *is_rep1 = cur;         cur += 16u;
    uint16_t *is_rep2 = cur;         cur += 16u;
    uint16_t *pos_slot_coder = cur;  cur += 64u * 64u;
    uint16_t *spec_pos_coder = cur;  cur += 114u;
    uint16_t *align_coder = cur;     cur += 16u;
    uint16_t *lit_probs = cur;

    LzmaLenDec len_dec, rep_len_dec;
    len_dec_init(&len_dec);
    len_dec_init(&rep_len_dec);

    LzmaRc rc;
    rc_init(&rc, in, in_len);

    uint32_t state = 0;
    uint32_t rep0 = 0, rep1 = 0, rep2 = 0, rep3 = 0;
    size_t now_pos = 0;
    uint8_t prev_byte = 0;

    while (!rc.corrup) {
        if (has_uncomp_size && (uint64_t)now_pos >= expected_size)
            break;
        if (now_pos >= out_cap) {
            rc.corrup = 1;
            break;
        }

        uint32_t pos_state = (uint32_t)now_pos & pos_state_mask;
        uint32_t match_idx = (state << 4) + pos_state;

        if (rc_decode_bit(&rc, &is_match[match_idx]) == 0) {
            uint32_t prev_shift = (lit_context_bits > 0) ? ((uint32_t)prev_byte >> (8u - lit_context_bits)) : 0u;
            uint32_t lit_state = ((((uint32_t)now_pos & lit_pos_mask) << lit_context_bits) + prev_shift);
            uint16_t *lprob = lit_probs + (lit_state * 0x300u);
            uint32_t sym = 1;
            if (state >= 7u) {
                uint8_t match_byte = (now_pos > (size_t)rep0) ? out[now_pos - (size_t)rep0 - 1u] : 0;
                uint32_t bit_mask = 0x100u;
                while (sym < 0x100u) {
                    bit_mask >>= 1;
                    uint32_t match_bit = match_byte & bit_mask;
                    uint32_t bit = rc_decode_bit(&rc, &lprob[(match_bit ? 0x100u : 0u) + bit_mask + sym]);
                    sym = (sym << 1) | bit;
                    if ((match_bit ? 1u : 0u) != bit) {
                        while (sym < 0x100u)
                            sym = (sym << 1) | rc_decode_bit(&rc, &lprob[sym]);
                        break;
                    }
                }
            } else {
                while (sym < 0x100u)
                    sym = (sym << 1) | rc_decode_bit(&rc, &lprob[sym]);
            }
            out[now_pos++] = (uint8_t)(sym & 0xFFu);
            prev_byte = (uint8_t)(sym & 0xFFu);
            state = (state < 4u) ? 0u : ((state < 10u) ? (state - 3u) : (state - 6u));
        } else {
            uint32_t length = 0;
            if (rc_decode_bit(&rc, &is_rep[state]) == 1) {
                if (has_uncomp_size && (uint64_t)now_pos >= expected_size)
                    break;
                if (rc_decode_bit(&rc, &is_rep0[state]) == 0) {
                    if (rc_decode_bit(&rc, &is_rep0_long[(state << 4) + pos_state]) == 0) {
                        state = (state < 7u) ? 9u : 11u;
                        length = 1u;
                    }
                } else {
                    uint32_t dist;
                    if (rc_decode_bit(&rc, &is_rep1[state]) == 0) {
                        dist = rep1;
                    } else {
                        if (rc_decode_bit(&rc, &is_rep2[state]) == 0) {
                            dist = rep2;
                        } else {
                            dist = rep3;
                            rep3 = rep2;
                        }
                        rep2 = rep1;
                    }
                    rep1 = rep0;
                    rep0 = dist;
                }
                if (length == 0) {
                    length = 2u + decode_length(&rc, &rep_len_dec, (int)pos_state);
                    state = (state < 7u) ? 8u : 11u;
                }
            } else {
                rep3 = rep2;
                rep2 = rep1;
                rep1 = rep0;
                length = 2u + decode_length(&rc, &len_dec, (int)pos_state);
                state = (state < 7u) ? 7u : 10u;

                uint32_t len_slot = (length < 6u) ? (length - 2u) : 3u;
                uint32_t pos_slot = rc_decode_bit_tree(&rc, pos_slot_coder + (len_slot << 6), 6);
                if (pos_slot >= 4u) {
                    int num_direct_bits = (int)((pos_slot >> 1) - 1u);
                    rep0 = ((2u | (pos_slot & 1u)) << num_direct_bits);
                    if (pos_slot < 14u) {
                        uint32_t base_idx = (1u << num_direct_bits) - 1u - (uint32_t)num_direct_bits;
                        rep0 += rc_decode_rev_bit_tree(&rc, spec_pos_coder + base_idx, num_direct_bits);
                    } else {
                        if (num_direct_bits >= 4) {
                            rep0 += (rc_decode_direct_bits(&rc, num_direct_bits - 4) << 4);
                            rep0 += rc_decode_rev_bit_tree(&rc, align_coder, 4);
                        }
                    }
                } else {
                    rep0 = pos_slot;
                }
            }

            if ((size_t)rep0 >= now_pos) {
                rc.corrup = 1;
                break;
            }
            size_t dist_back = (size_t)rep0 + 1u;
            for (uint32_t k = 0; k < length && now_pos < out_cap; k++) {
                if (has_uncomp_size && (uint64_t)now_pos >= expected_size)
                    break;
                out[now_pos] = out[now_pos - dist_back];
                now_pos++;
            }
            if (now_pos > 0)
                prev_byte = out[now_pos - 1u];
        }
    }

    free(probs);
    *out_written = now_pos;
    return rc.corrup ? -1 : 0;
}

/* ------------------------------------------------------------ 7z decoder */

enum {
    S7_END = 0x00,
    S7_HEADER = 0x01,
    S7_MAIN_STREAMS_INFO = 0x04,
    S7_FILES_INFO = 0x05,
    S7_PACK_INFO = 0x06,
    S7_UNPACK_INFO = 0x07,
    S7_SUB_STREAMS_INFO = 0x08,
    S7_SIZE = 0x09,
    S7_CRC = 0x0A,
    S7_FOLDER = 0x0B,
    S7_CODERS_UNPACK_SIZE = 0x0C,
    S7_NUM_UNPACK_STREAM = 0x0D,
    S7_EMPTY_STREAM = 0x0E,
    S7_EMPTY_FILE = 0x0F,
    S7_NAME = 0x11,
    S7_ENCODED_HEADER = 0x17
};

typedef struct {
    const uint8_t *p;
    const uint8_t *end;
    int err;
} S7Buf;

static uint64_t s7_u64(S7Buf *b)
{
    if (b->err || b->p >= b->end) {
        b->err = 1;
        return 0;
    }
    uint8_t first = *b->p++;
    if ((first & 0x80u) == 0)
        return (uint64_t)first;
    int extra = 0;
    uint8_t mask = 0x40u;
    while (extra < 7 && (first & mask) != 0) {
        extra++;
        mask >>= 1;
    }
    if (b->p + extra > b->end) {
        b->err = 1;
        return 0;
    }
    uint64_t val = (uint64_t)(first & (mask - 1u));
    for (int i = 0; i < extra; i++)
        val |= ((uint64_t)(*b->p++)) << (8 * (i + 1));
    return val;
}

static uint8_t s7_u8(S7Buf *b)
{
    if (b->err || b->p >= b->end) {
        b->err = 1;
        return 0;
    }
    return *b->p++;
}

static int s7_bool_vec(S7Buf *b, uint32_t count, uint8_t **out_flags)
{
    uint8_t *flags = (uint8_t *)calloc(count ? count : 1u, 1);
    if (!flags)
        return -1;
    uint8_t all_def = s7_u8(b);
    if (b->err) {
        free(flags);
        return -1;
    }
    if (all_def) {
        memset(flags, 1, count);
        *out_flags = flags;
        return 0;
    }
    uint8_t mask = 0;
    uint8_t byte_val = 0;
    for (uint32_t i = 0; i < count; i++) {
        if (mask == 0) {
            byte_val = s7_u8(b);
            if (b->err) {
                free(flags);
                return -1;
            }
            mask = 0x80u;
        }
        flags[i] = (byte_val & mask) ? 1u : 0u;
        mask >>= 1;
    }
    *out_flags = flags;
    return 0;
}

typedef struct {
    uint8_t codec_id[16];
    uint8_t codec_len;
    uint8_t props[32];
    uint32_t props_len;
    uint64_t unpack_size;
} S7Coder;

typedef struct {
    S7Coder *coders;
    uint32_t num_coders;
    uint64_t folder_unpack_size;
    uint32_t num_unpack_streams;
    uint64_t *sub_sizes;
} S7Folder;

typedef struct {
    uint64_t pack_pos;
    uint64_t *pack_sizes;
    uint32_t num_pack_streams;
    S7Folder *folders;
    uint32_t num_folders;
} S7Streams;

static void s7_streams_free(S7Streams *st)
{
    free(st->pack_sizes);
    st->pack_sizes = NULL;
    if (st->folders) {
        for (uint32_t i = 0; i < st->num_folders; i++) {
            free(st->folders[i].coders);
            free(st->folders[i].sub_sizes);
        }
        free(st->folders);
        st->folders = NULL;
    }
}

static int s7_parse_pack_info(S7Buf *b, S7Streams *st)
{
    st->pack_pos = s7_u64(b);
    uint64_t npack = s7_u64(b);
    if (b->err || npack > 65536u)
        return -1;
    st->num_pack_streams = (uint32_t)npack;
    if (st->num_pack_streams > 0) {
        st->pack_sizes = (uint64_t *)calloc(st->num_pack_streams, sizeof(uint64_t));
        if (!st->pack_sizes)
            return -1;
    }
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_SIZE) {
            for (uint32_t i = 0; i < st->num_pack_streams; i++)
                st->pack_sizes[i] = s7_u64(b);
        } else if (id == S7_CRC) {
            uint8_t *defs = NULL;
            if (s7_bool_vec(b, st->num_pack_streams, &defs) != 0)
                return -1;
            for (uint32_t i = 0; i < st->num_pack_streams; i++) {
                if (defs[i]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    return -1;
}

static int s7_parse_unpack_info(S7Buf *b, S7Streams *st)
{
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_FOLDER) {
            uint64_t nf = s7_u64(b);
            uint8_t ext = s7_u8(b);
            if (b->err || ext != 0 || nf > 65536u)
                return -1;
            st->num_folders = (uint32_t)nf;
            if (st->num_folders > 0) {
                st->folders = (S7Folder *)calloc(st->num_folders, sizeof(S7Folder));
                if (!st->folders)
                    return -1;
            }
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t nc = s7_u64(b);
                if (b->err || nc == 0 || nc > 32u)
                    return -1;
                st->folders[f].num_coders = (uint32_t)nc;
                st->folders[f].num_unpack_streams = 1;
                st->folders[f].coders = (S7Coder *)calloc((size_t)nc, sizeof(S7Coder));
                if (!st->folders[f].coders)
                    return -1;
                uint64_t total_in = 0, total_out = 0;
                for (uint32_t c = 0; c < st->folders[f].num_coders; c++) {
                    uint8_t flags = s7_u8(b);
                    if (b->err)
                        return -1;
                    uint8_t id_size = (uint8_t)(flags & 0x0Fu);
                    int is_complex = (flags & 0x10u) ? 1 : 0;
                    int has_attrs = (flags & 0x20u) ? 1 : 0;
                    if (id_size == 0 || id_size > 16u || b->p + id_size > b->end)
                        return -1;
                    st->folders[f].coders[c].codec_len = id_size;
                    memcpy(st->folders[f].coders[c].codec_id, b->p, id_size);
                    b->p += id_size;
                    uint64_t in_s = 1, out_s = 1;
                    if (is_complex) {
                        in_s = s7_u64(b);
                        out_s = s7_u64(b);
                    }
                    total_in += in_s;
                    total_out += out_s;
                    if (has_attrs) {
                        uint64_t plen = s7_u64(b);
                        if (b->err || b->p + plen > b->end)
                            return -1;
                        size_t copy_p = (size_t)(plen > sizeof(st->folders[f].coders[c].props)
                                                       ? sizeof(st->folders[f].coders[c].props)
                                                       : plen);
                        memcpy(st->folders[f].coders[c].props, b->p, copy_p);
                        st->folders[f].coders[c].props_len = (uint32_t)copy_p;
                        b->p += plen;
                    }
                }
                uint64_t num_binds = total_out > 0 ? (total_out - 1u) : 0;
                for (uint64_t k = 0; k < num_binds; k++) {
                    (void)s7_u64(b);
                    (void)s7_u64(b);
                }
                uint64_t num_packed = (total_in > num_binds) ? (total_in - num_binds) : 1u;
                if (num_packed > 1u) {
                    for (uint64_t k = 0; k < num_packed; k++)
                        (void)s7_u64(b);
                }
            }
        } else if (id == S7_CODERS_UNPACK_SIZE) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t f_out = 0;
                for (uint32_t c = 0; c < st->folders[f].num_coders; c++) {
                    uint64_t us = s7_u64(b);
                    st->folders[f].coders[c].unpack_size = us;
                    if (us > f_out)
                        f_out = us;
                }
                st->folders[f].folder_unpack_size = f_out;
            }
        } else if (id == S7_CRC) {
            uint8_t *defs = NULL;
            if (s7_bool_vec(b, st->num_folders, &defs) != 0)
                return -1;
            for (uint32_t f = 0; f < st->num_folders; f++) {
                if (defs[f]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    return -1;
}

static int s7_parse_sub_streams_info(S7Buf *b, S7Streams *st)
{
    for (uint32_t f = 0; f < st->num_folders; f++)
        st->folders[f].num_unpack_streams = 1;
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_u8(b);
        if (id == S7_END)
            break;
        if (id == S7_NUM_UNPACK_STREAM) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint64_t nus = s7_u64(b);
                if (b->err || nus > 65536u)
                    return -1;
                st->folders[f].num_unpack_streams = (uint32_t)nus;
            }
        } else if (id == S7_SIZE) {
            for (uint32_t f = 0; f < st->num_folders; f++) {
                uint32_t nus = st->folders[f].num_unpack_streams;
                if (nus == 0)
                    continue;
                st->folders[f].sub_sizes = (uint64_t *)calloc(nus, sizeof(uint64_t));
                if (!st->folders[f].sub_sizes)
                    return -1;
                uint64_t sum = 0;
                for (uint32_t s = 0; s + 1 < nus; s++) {
                    uint64_t sz = s7_u64(b);
                    st->folders[f].sub_sizes[s] = sz;
                    sum += sz;
                }
                if (sum <= st->folders[f].folder_unpack_size)
                    st->folders[f].sub_sizes[nus - 1] = st->folders[f].folder_unpack_size - sum;
            }
        } else if (id == S7_CRC) {
            uint32_t total_subs = 0;
            for (uint32_t f = 0; f < st->num_folders; f++)
                total_subs += st->folders[f].num_unpack_streams;
            uint8_t *defs = NULL;
            if (s7_bool_vec(b, total_subs, &defs) != 0)
                return -1;
            for (uint32_t i = 0; i < total_subs; i++) {
                if (defs[i]) {
                    if (b->p + 4 > b->end) {
                        free(defs);
                        return -1;
                    }
                    b->p += 4;
                }
            }
            free(defs);
        } else {
            return -1;
        }
    }
    for (uint32_t f = 0; f < st->num_folders; f++) {
        if (!st->folders[f].sub_sizes && st->folders[f].num_unpack_streams == 1) {
            st->folders[f].sub_sizes = (uint64_t *)calloc(1, sizeof(uint64_t));
            if (!st->folders[f].sub_sizes)
                return -1;
            st->folders[f].sub_sizes[0] = st->folders[f].folder_unpack_size;
        }
    }
    return 0;
}

static int s7_parse_streams_info(S7Buf *b, S7Streams *st)
{
    while (!b->err && b->p < b->end) {
        uint8_t id = s7_u8(b);
        if (id == S7_END)
            return 0;
        if (id == S7_PACK_INFO) {
            if (s7_parse_pack_info(b, st) != 0)
                return -1;
        } else if (id == S7_UNPACK_INFO) {
            if (s7_parse_unpack_info(b, st) != 0)
                return -1;
        } else if (id == S7_SUB_STREAMS_INFO) {
            if (s7_parse_sub_streams_info(b, st) != 0)
                return -1;
        } else {
            return -1;
        }
    }
    return -1;
}

static void s7_utf16le_to_utf8(const uint8_t *src, size_t byte_len, char *dst, size_t dst_cap)
{
    size_t o = 0;
    for (size_t i = 0; i + 1 < byte_len && o + 4 < dst_cap; i += 2) {
        uint16_t ch = (uint16_t)src[i] | ((uint16_t)src[i + 1] << 8);
        if (ch == 0)
            break;
        if (ch < 0x80u) {
            dst[o++] = (char)ch;
        } else if (ch < 0x800u) {
            dst[o++] = (char)(0xC0u | (ch >> 6));
            dst[o++] = (char)(0x80u | (ch & 0x3Fu));
        } else {
            dst[o++] = (char)(0xE0u | (ch >> 12));
            dst[o++] = (char)(0x80u | ((ch >> 6) & 0x3Fu));
            dst[o++] = (char)(0x80u | (ch & 0x3Fu));
        }
    }
    dst[o] = 0;
}

static int lzma2_decode_stream(const uint8_t *in, size_t in_len,
                               uint8_t *out, size_t out_cap, size_t *out_written)
{
    *out_written = 0;
    size_t ip = 0;
    size_t op = 0;
    int first_chunk = 1;
    uint8_t props5[5] = { 0, 0, 0, 0, 0 };
    int has_props = 0;

    while (ip < in_len) {
        uint8_t ctrl = in[ip++];
        if (ctrl == 0x00u)
            break;

        if (ctrl >= 0x80u) {
            if (ip + 4u > in_len)
                return -1;
            uint32_t unp_sz = (((uint32_t)(ctrl & 0x1Fu)) << 16) |
                              (((uint32_t)in[ip]) << 8) |
                              ((uint32_t)in[ip + 1u]);
            unp_sz += 1u;
            uint32_t pack_sz = ((((uint32_t)in[ip + 2u]) << 8) | ((uint32_t)in[ip + 3u])) + 1u;
            ip += 4u;

            uint8_t mode = (ctrl >> 5) & 0x03u;
            if (mode >= 2u) {
                if (ip >= in_len)
                    return -1;
                uint8_t lpp = in[ip++];
                if (lpp >= 225u)
                    return -1;
                props5[0] = lpp;
                has_props = 1;
                first_chunk = 0;
            } else if (first_chunk) {
                return -1;
            }

            if (!has_props || (size_t)pack_sz > in_len - ip || op + (size_t)unp_sz > out_cap)
                return -1;

            size_t chunk_out = 0;
            if (lzma_decode_stream(props5, in + ip, (size_t)pack_sz,
                                   out + op, out_cap - op, 1, (uint64_t)unp_sz, &chunk_out) != 0)
                return -1;

            ip += (size_t)pack_sz;
            op += chunk_out;
        } else if (ctrl == 0x01u || ctrl == 0x02u) {
            if (ip + 2u > in_len)
                return -1;
            uint32_t usz = ((((uint32_t)in[ip]) << 8) | ((uint32_t)in[ip + 1u])) + 1u;
            ip += 2u;
            if ((size_t)usz > in_len - ip || op + (size_t)usz > out_cap)
                return -1;
            memcpy(out + op, in + ip, (size_t)usz);
            ip += (size_t)usz;
            op += (size_t)usz;
            first_chunk = 0;
        } else {
            return -1;
        }
    }

    *out_written = op;
    return 0;
}

static void bcj_x86_filter(uint8_t *data, size_t len)
{
    if (len < 5u)
        return;
    size_t i = 0;
    while (i + 4u < len) {
        if (data[i] == 0xE8u || data[i] == 0xE9u) {
            uint32_t addr = (uint32_t)data[i + 1u] |
                            ((uint32_t)data[i + 2u] << 8) |
                            ((uint32_t)data[i + 3u] << 16) |
                            ((uint32_t)data[i + 4u] << 24);
            uint32_t rel = addr - (uint32_t)(i + 5u);
            data[i + 1u] = (uint8_t)(rel & 0xFFu);
            data[i + 2u] = (uint8_t)((rel >> 8) & 0xFFu);
            data[i + 3u] = (uint8_t)((rel >> 16) & 0xFFu);
            data[i + 4u] = (uint8_t)((rel >> 24) & 0xFFu);
            i += 4u;
        }
        i++;
    }
}

static void delta_filter(uint8_t *data, size_t len, uint32_t dist)
{
    if (dist < 1u || dist > 256u || len <= dist)
        return;
    for (size_t i = dist; i < len; i++)
        data[i] = (uint8_t)((data[i] + data[i - dist]) & 0xFFu);
}

static int s7_decode_folder(const uint8_t *packed, size_t packed_len,
                            const S7Folder *folder, uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (!folder || folder->num_coders == 0 || folder->folder_unpack_size > MAX_STREAM_MEM)
        return -1;

    size_t final_cap = (size_t)folder->folder_unpack_size;
    uint8_t *cur_buf = (uint8_t *)malloc(packed_len ? packed_len : 1u);
    if (!cur_buf)
        return -1;
    if (packed_len > 0)
        memcpy(cur_buf, packed, packed_len);
    size_t cur_len = packed_len;

    for (uint32_t c = 0; c < folder->num_coders; c++) {
        const S7Coder *cd = &folder->coders[c];
        size_t target_cap = (size_t)cd->unpack_size;
        if (target_cap > MAX_STREAM_MEM) {
            free(cur_buf);
            return -1;
        }

        if (cd->codec_len == 1u && cd->codec_id[0] == 0x00u) {
            if (cur_len > target_cap && target_cap > 0u)
                cur_len = target_cap;
        } else if (cd->codec_len == 3u &&
                   cd->codec_id[0] == 0x03u && cd->codec_id[1] == 0x01u && cd->codec_id[2] == 0x01u) {
            if (cd->props_len < 5u) {
                free(cur_buf);
                return -1;
            }
            size_t alloc_cap = target_cap ? target_cap : (cur_len * 4u + 64u);
            if (alloc_cap > MAX_STREAM_MEM)
                alloc_cap = MAX_STREAM_MEM;
            uint8_t *ubuf = (uint8_t *)malloc(alloc_cap);
            if (!ubuf) {
                free(cur_buf);
                return -1;
            }
            size_t ulen = 0;
            if (lzma_decode_stream(cd->props, cur_buf, cur_len, ubuf, alloc_cap,
                                   target_cap > 0u ? 1 : 0, cd->unpack_size, &ulen) != 0) {
                free(ubuf);
                free(cur_buf);
                return -1;
            }
            free(cur_buf);
            cur_buf = ubuf;
            cur_len = ulen;
        } else if (cd->codec_len == 1u && cd->codec_id[0] == 0x21u) {
            size_t alloc_cap = target_cap ? target_cap : (cur_len * 4u + 64u);
            if (alloc_cap > MAX_STREAM_MEM)
                alloc_cap = MAX_STREAM_MEM;
            uint8_t *ubuf = (uint8_t *)malloc(alloc_cap);
            if (!ubuf) {
                free(cur_buf);
                return -1;
            }
            size_t ulen = 0;
            if (lzma2_decode_stream(cur_buf, cur_len, ubuf, alloc_cap, &ulen) != 0) {
                free(ubuf);
                free(cur_buf);
                return -1;
            }
            free(cur_buf);
            cur_buf = ubuf;
            cur_len = ulen;
        } else if (cd->codec_len == 4u &&
                   cd->codec_id[0] == 0x03u && cd->codec_id[1] == 0x03u &&
                   cd->codec_id[2] == 0x01u && cd->codec_id[3] == 0x03u) {
            bcj_x86_filter(cur_buf, cur_len);
        } else if (cd->codec_len == 1u && cd->codec_id[0] == 0x03u) {
            uint32_t dist = (cd->props_len >= 1u) ? ((uint32_t)cd->props[0] + 1u) : 1u;
            delta_filter(cur_buf, cur_len, dist);
        } else {
            free(cur_buf);
            return -1;
        }
    }

    if (cur_len > final_cap && final_cap > 0u)
        cur_len = final_cap;
    *out_buf = cur_buf;
    *out_len = cur_len;
    return 0;
}

int arc_codec_extract_7z(FileJob *j, const char *arc_path, const char *dest_dir)
{
    int fd = open(arc_path, O_RDONLY);
    if (fd < 0) {
        job_note_error(j, "cannot open", arc_path);
        return FO_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 32) {
        close(fd);
        job_note_error(j, "invalid 7z file", arc_path);
        return FO_ERR_ARC;
    }

    uint64_t fsize = (uint64_t)st.st_size;
    uint8_t sig_hdr[32];
    if (read_exact_fd(fd, 0, sig_hdr, 32) != 0) {
        close(fd);
        job_note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }

    static const uint8_t sig7z[6] = { 0x37, 0x7A, 0xBC, 0xAF, 0x27, 0x1C };
    if (memcmp(sig_hdr, sig7z, 6) != 0) {
        close(fd);
        job_note_error(j, "bad 7z signature", arc_path);
        return FO_ERR_ARC;
    }

    uint64_t next_hdr_off = rd64_le(sig_hdr + 12);
    uint64_t next_hdr_size = rd64_le(sig_hdr + 20);
    if (next_hdr_size > 32u * 1024u * 1024u || 32ull + next_hdr_off + next_hdr_size > fsize) {
        close(fd);
        job_note_error(j, "invalid 7z header", arc_path);
        return FO_ERR_ARC;
    }

    uint8_t *hdr_raw = (uint8_t *)malloc((size_t)(next_hdr_size ? next_hdr_size : 1u));
    if (!hdr_raw) {
        close(fd);
        return FO_ERR_NOMEM;
    }
    if (next_hdr_size > 0 && read_exact_fd(fd, 32ull + next_hdr_off, hdr_raw, (size_t)next_hdr_size) != 0) {
        free(hdr_raw);
        close(fd);
        job_note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }

    uint8_t *work_hdr = hdr_raw;
    size_t work_hdr_len = (size_t)next_hdr_size;

    if (work_hdr_len > 0 && work_hdr[0] == S7_ENCODED_HEADER) {
        S7Buf eb = { work_hdr + 1, work_hdr + work_hdr_len, 0 };
        S7Streams est;
        memset(&est, 0, sizeof est);
        if (s7_parse_streams_info(&eb, &est) != 0 || est.num_folders == 0 ||
            est.num_pack_streams == 0 || est.pack_sizes[0] > MAX_STREAM_MEM) {
            s7_streams_free(&est);
            free(hdr_raw);
            close(fd);
            job_note_error(j, "7z encoded header unsupported", arc_path);
            return FO_ERR_ARC;
        }
        uint64_t eoff = 32ull + est.pack_pos;
        size_t esz = (size_t)est.pack_sizes[0];
        if (eoff + esz > fsize) {
            s7_streams_free(&est);
            free(hdr_raw);
            close(fd);
            job_note_error(j, "corrupt 7z encoded header", arc_path);
            return FO_ERR_ARC;
        }
        uint8_t *epacked = (uint8_t *)malloc(esz ? esz : 1u);
        uint8_t *edec = NULL;
        size_t edec_len = 0;
        if (!epacked || read_exact_fd(fd, eoff, epacked, esz) != 0 ||
            s7_decode_folder(epacked, esz, &est.folders[0], &edec, &edec_len) != 0) {
            free(epacked);
            free(edec);
            s7_streams_free(&est);
            free(hdr_raw);
            close(fd);
            job_note_error(j, "7z header decode failed", arc_path);
            return FO_ERR_ARC;
        }
        free(epacked);
        s7_streams_free(&est);
        work_hdr = edec;
        work_hdr_len = edec_len;
    }

    if (work_hdr_len == 0 || work_hdr[0] != S7_HEADER) {
        if (work_hdr != hdr_raw)
            free(work_hdr);
        free(hdr_raw);
        close(fd);
        job_note_error(j, "invalid 7z header block", arc_path);
        return FO_ERR_ARC;
    }

    S7Buf hb = { work_hdr + 1, work_hdr + work_hdr_len, 0 };
    S7Streams streams;
    memset(&streams, 0, sizeof streams);

    uint32_t num_files = 0;
    uint8_t *empty_stream = NULL;
    uint8_t *empty_file = NULL;
    char (*names)[FO_NAME] = NULL;

    while (!hb.err && hb.p < hb.end) {
        uint8_t nid = s7_u8(&hb);
        if (nid == S7_END)
            break;
        if (nid == S7_MAIN_STREAMS_INFO) {
            if (s7_parse_streams_info(&hb, &streams) != 0) {
                hb.err = 1;
                break;
            }
        } else if (nid == S7_FILES_INFO) {
            uint64_t nf = s7_u64(&hb);
            if (hb.err || nf > MAX_7Z_ENTRIES) {
                hb.err = 1;
                break;
            }
            num_files = (uint32_t)nf;
            names = (char (*)[FO_NAME])calloc(num_files ? num_files : 1u, FO_NAME);
            if (!names) {
                hb.err = 1;
                break;
            }
            while (!hb.err && hb.p < hb.end) {
                uint8_t fid = s7_u8(&hb);
                if (fid == S7_END)
                    break;
                uint64_t prop_size = s7_u64(&hb);
                if (hb.err || hb.p + prop_size > hb.end) {
                    hb.err = 1;
                    break;
                }
                S7Buf pb = { hb.p, hb.p + prop_size, 0 };
                if (fid == S7_EMPTY_STREAM) {
                    free(empty_stream);
                    empty_stream = NULL;
                    if (s7_bool_vec(&pb, num_files, &empty_stream) != 0)
                        hb.err = 1;
                } else if (fid == S7_EMPTY_FILE) {
                    uint32_t n_empty = 0;
                    if (empty_stream) {
                        for (uint32_t i = 0; i < num_files; i++) {
                            if (empty_stream[i])
                                n_empty++;
                        }
                    }
                    free(empty_file);
                    empty_file = NULL;
                    if (s7_bool_vec(&pb, n_empty, &empty_file) != 0)
                        hb.err = 1;
                } else if (fid == S7_NAME) {
                    uint8_t ext = s7_u8(&pb);
                    if (pb.err || ext != 0) {
                        hb.err = 1;
                        break;
                    }
                    const uint8_t *np = pb.p;
                    for (uint32_t i = 0; i < num_files; i++) {
                        size_t rem_b = (size_t)(pb.end - np);
                        size_t n_chars_bytes = 0;
                        while (n_chars_bytes + 1 < rem_b) {
                            if (np[n_chars_bytes] == 0 && np[n_chars_bytes + 1] == 0)
                                break;
                            n_chars_bytes += 2;
                        }
                        s7_utf16le_to_utf8(np, n_chars_bytes, names[i], FO_NAME);
                        np += n_chars_bytes + 2;
                        if (np > pb.end)
                            break;
                    }
                }
                hb.p += prop_size;
            }
        } else {
            uint64_t skip_sz = s7_u64(&hb);
            if (hb.err || hb.p + skip_sz > hb.end) {
                hb.err = 1;
                break;
            }
            hb.p += skip_sz;
        }
    }

    if (hb.err || !names) {
        free(names);
        free(empty_stream);
        free(empty_file);
        s7_streams_free(&streams);
        if (work_hdr != hdr_raw)
            free(work_hdr);
        free(hdr_raw);
        close(fd);
        job_note_error(j, "corrupt 7z archive", arc_path);
        return FO_ERR_ARC;
    }

    if (fo_mkdirs(dest_dir) != FO_OK) {
        free(names);
        free(empty_stream);
        free(empty_file);
        s7_streams_free(&streams);
        if (work_hdr != hdr_raw)
            free(work_hdr);
        free(hdr_raw);
        close(fd);
        job_note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }

    uint64_t total_bytes = 0;
    for (uint32_t f = 0; f < streams.num_folders; f++)
        total_bytes += streams.folders[f].folder_unpack_size;
    uint64_t tk = (total_bytes + 1023u) >> 10;
    pthread_mutex_lock(&j->lock);
    j->total_kb = tk > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tk;
    pthread_mutex_unlock(&j->lock);

    typedef struct {
        int has_data;
        uint32_t folder_idx;
        uint64_t offset;
        uint64_t size;
    } S7FileLoc;

    S7FileLoc *locs = (S7FileLoc *)calloc(num_files ? num_files : 1u, sizeof(S7FileLoc));
    uint32_t empty_idx = 0;
    if (locs) {
        uint32_t cur_f = 0, cur_s = 0;
        uint64_t cur_off = 0;
        for (uint32_t i = 0; i < num_files; i++) {
            int is_emp = (empty_stream && empty_stream[i]) ? 1 : 0;
            if (is_emp)
                continue;
            while (cur_f < streams.num_folders && cur_s >= streams.folders[cur_f].num_unpack_streams) {
                cur_f++;
                cur_s = 0;
                cur_off = 0;
            }
            if (cur_f < streams.num_folders) {
                uint64_t ssz = streams.folders[cur_f].sub_sizes ? streams.folders[cur_f].sub_sizes[cur_s] : 0;
                locs[i].has_data = 1;
                locs[i].folder_idx = cur_f;
                locs[i].offset = cur_off;
                locs[i].size = ssz;
                cur_off += ssz;
                cur_s++;
            }
        }
    }

    uint8_t **folder_bufs = NULL;
    size_t *folder_lens = NULL;
    int *folder_tried = NULL;
    if (streams.num_folders > 0) {
        folder_bufs = (uint8_t **)calloc(streams.num_folders, sizeof(uint8_t *));
        folder_lens = (size_t *)calloc(streams.num_folders, sizeof(size_t));
        folder_tried = (int *)calloc(streams.num_folders, sizeof(int));
    }

    int result = FO_OK;
    uint64_t carry = 0;

    for (uint32_t i = 0; i < num_files; i++) {
        if (job_cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        if (!names[i][0])
            continue;

        int is_emp = (empty_stream && empty_stream[i]) ? 1 : 0;
        int is_dir = 0;
        if (is_emp) {
            int is_ef = (empty_file && empty_idx < num_files) ? empty_file[empty_idx++] : 0;
            is_dir = is_ef ? 0 : 1;
        } else {
            size_t nlen = strlen(names[i]);
            if (nlen > 0 && (names[i][nlen - 1] == '/' || names[i][nlen - 1] == '\\'))
                is_dir = 1;
        }

        job_set_current(j, arc_base_name(names[i]));
        char target[FO_PATH];
        if (prepare_target(j, dest_dir, names[i], is_dir, target, sizeof target) != FO_OK)
            continue;
        if (is_dir)
            continue;

        if (is_emp || !locs || !locs[i].has_data) {
            int wrc = write_buffer_to_file(j, target, (const uint8_t *)"", 0, &carry);
            if (wrc == FO_ERR_CANCEL) {
                result = FO_ERR_CANCEL;
                break;
            }
            continue;
        }

        uint32_t fidx = locs[i].folder_idx;
        if (fidx < streams.num_folders && folder_tried && !folder_tried[fidx]) {
            folder_tried[fidx] = 1;
            uint64_t p_off = 32ull + streams.pack_pos;
            for (uint32_t pf = 0; pf < fidx && pf < streams.num_pack_streams; pf++)
                p_off += streams.pack_sizes[pf];
            uint64_t p_sz = (fidx < streams.num_pack_streams) ? streams.pack_sizes[fidx] : 0;

            if (p_sz <= MAX_STREAM_MEM && p_off + p_sz <= fsize) {
                uint8_t *pbuf = (uint8_t *)malloc((size_t)(p_sz ? p_sz : 1u));
                if (pbuf && read_exact_fd(fd, p_off, pbuf, (size_t)p_sz) == 0) {
                    (void)s7_decode_folder(pbuf, (size_t)p_sz, &streams.folders[fidx],
                                           &folder_bufs[fidx], &folder_lens[fidx]);
                }
                free(pbuf);
            }
        }

        if (fidx < streams.num_folders && folder_bufs && folder_bufs[fidx] &&
            locs[i].offset + locs[i].size <= (uint64_t)folder_lens[fidx]) {
            int wrc = write_buffer_to_file(j, target, folder_bufs[fidx] + locs[i].offset,
                                           (size_t)locs[i].size, &carry);
            if (wrc == FO_ERR_CANCEL) {
                result = FO_ERR_CANCEL;
                break;
            }
        } else {
            job_note_error(j, "7z stream unsupported", names[i]);
            unlink(target);
        }
    }

    if (folder_bufs) {
        for (uint32_t f = 0; f < streams.num_folders; f++)
            free(folder_bufs[f]);
        free(folder_bufs);
    }
    free(folder_lens);
    free(folder_tried);
    free(locs);
    free(names);
    free(empty_stream);
    free(empty_file);
    s7_streams_free(&streams);
    if (work_hdr != hdr_raw)
        free(work_hdr);
    free(hdr_raw);
    close(fd);
    return result;
}

/* ------------------------------------------------------------ RAR4 + RAR5 decoder */

#define RAR_HUFF_MAX_SYMS 299u
#define RAR_HUFF_MAX_BITS 15u
#define RAR_WIN_SIZE (4u * 1024u * 1024u)
#define RAR_WIN_MASK (RAR_WIN_SIZE - 1u)

typedef struct {
    const uint8_t *in;
    size_t in_len;
    size_t byte_pos;
    int bit_pos;
} RarBitReader;

static uint32_t rbr_bits(RarBitReader *r, int n)
{
    uint32_t val = 0;
    while (n > 0) {
        if (r->byte_pos >= r->in_len)
            return val;
        int avail = 8 - r->bit_pos;
        int take = n < avail ? n : avail;
        uint32_t shift = (uint32_t)(avail - take);
        uint32_t mask = ((1u << take) - 1u) << shift;
        val = (val << take) | (((uint32_t)r->in[r->byte_pos] & mask) >> shift);
        r->bit_pos += take;
        if (r->bit_pos >= 8) {
            r->bit_pos = 0;
            r->byte_pos++;
        }
        n -= take;
    }
    return val;
}

typedef struct {
    int num_syms;
    uint8_t lens[RAR_HUFF_MAX_SYMS];
    uint32_t sym_from_len[RAR_HUFF_MAX_BITS + 2u];
    uint32_t code_from_len[RAR_HUFF_MAX_BITS + 2u];
    uint32_t syms[RAR_HUFF_MAX_SYMS];
} RarHuffTable;

static int rar_huff_build(RarHuffTable *ht, const uint8_t *lens, int num_syms)
{
    if (num_syms <= 0 || num_syms > (int)RAR_HUFF_MAX_SYMS)
        return -1;
    ht->num_syms = num_syms;
    uint32_t counts[RAR_HUFF_MAX_BITS + 2u];
    memset(counts, 0, sizeof counts);
    for (int i = 0; i < num_syms; i++) {
        uint8_t l = lens[i];
        if (l > RAR_HUFF_MAX_BITS)
            l = 0;
        ht->lens[i] = l;
        counts[l]++;
    }
    uint32_t code = 0;
    uint32_t sym_idx = 0;
    ht->code_from_len[0] = 0;
    ht->sym_from_len[0] = 0;
    for (uint32_t bits = 1; bits <= RAR_HUFF_MAX_BITS; bits++) {
        code = (code + counts[bits - 1u]) << 1;
        ht->code_from_len[bits] = code;
        ht->sym_from_len[bits] = sym_idx;
        sym_idx += counts[bits];
    }
    uint32_t offsets[RAR_HUFF_MAX_BITS + 2u];
    for (uint32_t bits = 1; bits <= RAR_HUFF_MAX_BITS; bits++)
        offsets[bits] = ht->sym_from_len[bits];
    for (int i = 0; i < num_syms; i++) {
        uint8_t l = ht->lens[i];
        if (l > 0) {
            uint32_t pos = offsets[l]++;
            if (pos < RAR_HUFF_MAX_SYMS)
                ht->syms[pos] = (uint32_t)i;
        }
    }
    return 0;
}

static int rar_huff_decode(RarHuffTable *ht, RarBitReader *r)
{
    uint32_t code = 0;
    for (uint32_t bits = 1; bits <= RAR_HUFF_MAX_BITS; bits++) {
        if (r->byte_pos >= r->in_len)
            return -1;
        code = (code << 1) | rbr_bits(r, 1);
        uint32_t count = ht->sym_from_len[bits + 1u] - ht->sym_from_len[bits];
        if (count > 0 && code >= ht->code_from_len[bits]) {
            uint32_t diff = code - ht->code_from_len[bits];
            if (diff < count) {
                uint32_t idx = ht->sym_from_len[bits] + diff;
                if (idx < RAR_HUFF_MAX_SYMS)
                    return (int)ht->syms[idx];
            }
        }
    }
    return -1;
}

static int rar4_decode_lzss_huff(const uint8_t *packed, size_t packed_len,
                                 uint64_t unp_size, uint8_t **out_buf, size_t *out_len)
{
    *out_buf = NULL;
    *out_len = 0;
    if (unp_size > MAX_STREAM_MEM)
        return -1;

    size_t cap = (size_t)unp_size;
    uint8_t *out = (uint8_t *)malloc(cap ? cap : 1u);
    uint8_t *win = (uint8_t *)calloc(RAR_WIN_SIZE, 1);
    if (!out || !win) {
        free(out);
        free(win);
        return -1;
    }

    RarBitReader r = { packed, packed_len, 0, 0 };
    uint32_t wpos = 0;
    size_t opos = 0;
    uint32_t old_dist[4] = { 0, 0, 0, 0 };
    uint32_t old_len = 0;

    RarHuffTable main_ht, dist_ht, len_ht;
    uint8_t main_lens[299], dist_lens[64], len_lens[28];

    /* Build initial default code length tables */
    for (int i = 0; i < 299; i++) main_lens[i] = 8;
    for (int i = 0; i < 64; i++)  dist_lens[i] = 6;
    for (int i = 0; i < 28; i++)  len_lens[i] = 5;
    rar_huff_build(&main_ht, main_lens, 299);
    rar_huff_build(&dist_ht, dist_lens, 60);
    rar_huff_build(&len_ht, len_lens, 28);

    while (opos < cap && r.byte_pos < r.in_len) {
        int sym = rar_huff_decode(&main_ht, &r);
        if (sym < 0)
            break;

        if (sym < 256) {
            uint8_t b = (uint8_t)sym;
            win[wpos++ & RAR_WIN_MASK] = b;
            out[opos++] = b;
        } else if (sym == 256) {
            /* Table refresh flag in RAR compressed stream */
            uint8_t bit_lens[20];
            for (int i = 0; i < 20; i++)
                bit_lens[i] = (uint8_t)rbr_bits(&r, 4);
            RarHuffTable bit_ht;
            if (rar_huff_build(&bit_ht, bit_lens, 20) == 0) {
                int i = 0;
                while (i < 299 + 60 + 28 && r.byte_pos < r.in_len) {
                    int bsym = rar_huff_decode(&bit_ht, &r);
                    if (bsym < 0)
                        break;
                    if (bsym < 16) {
                        uint8_t val = (uint8_t)bsym;
                        if (i < 299) main_lens[i] = val;
                        else if (i < 299 + 60) dist_lens[i - 299] = val;
                        else len_lens[i - 299 - 60] = val;
                        i++;
                    } else if (bsym == 16) {
                        int rep = (int)rbr_bits(&r, 3) + 3;
                        uint8_t prev = 0;
                        if (i > 0) {
                            if (i <= 299) prev = main_lens[i - 1];
                            else if (i <= 299 + 60) prev = dist_lens[i - 299 - 1];
                            else prev = len_lens[i - 299 - 60 - 1];
                        }
                        while (rep-- > 0 && i < 299 + 60 + 28) {
                            if (i < 299) main_lens[i] = prev;
                            else if (i < 299 + 60) dist_lens[i - 299] = prev;
                            else len_lens[i - 299 - 60] = prev;
                            i++;
                        }
                    } else if (bsym == 17) {
                        int rep = (int)rbr_bits(&r, 3) + 3;
                        while (rep-- > 0 && i < 299 + 60 + 28) {
                            if (i < 299) main_lens[i] = 0;
                            else if (i < 299 + 60) dist_lens[i - 299] = 0;
                            else len_lens[i - 299 - 60] = 0;
                            i++;
                        }
                    } else {
                        int rep = (int)rbr_bits(&r, 7) + 11;
                        while (rep-- > 0 && i < 299 + 60 + 28) {
                            if (i < 299) main_lens[i] = 0;
                            else if (i < 299 + 60) dist_lens[i - 299] = 0;
                            else len_lens[i - 299 - 60] = 0;
                            i++;
                        }
                    }
                }
                rar_huff_build(&main_ht, main_lens, 299);
                rar_huff_build(&dist_ht, dist_lens, 60);
                rar_huff_build(&len_ht, len_lens, 28);
            }
        } else if (sym >= 257 && sym <= 260) {
            int ridx = sym - 257;
            uint32_t dist = old_dist[ridx];
            for (int k = ridx; k > 0; k--)
                old_dist[k] = old_dist[k - 1];
            old_dist[0] = dist;

            int lsym = rar_huff_decode(&len_ht, &r);
            uint32_t mlen = (lsym >= 0) ? ((uint32_t)lsym + 2u) : 2u;
            old_len = mlen;

            if (dist > 0 && dist <= RAR_WIN_SIZE) {
                for (uint32_t k = 0; k < mlen && opos < cap; k++) {
                    uint8_t b = win[(wpos - dist) & RAR_WIN_MASK];
                    win[wpos++ & RAR_WIN_MASK] = b;
                    out[opos++] = b;
                }
            }
        } else {
            uint32_t mlen = (sym < 299) ? ((uint32_t)(sym - 261 + 4)) : (old_len ? old_len : 3u);
            int dsym = rar_huff_decode(&dist_ht, &r);
            uint32_t dist = 1u;
            if (dsym >= 0) {
                if (dsym < 4) {
                    dist = (uint32_t)(dsym + 1);
                } else {
                    int dbits = (dsym - 2) / 2;
                    if (dbits > 24)
                        dbits = 24;
                    uint32_t base = (2u + ((uint32_t)dsym & 1u)) << dbits;
                    dist = base + rbr_bits(&r, dbits) + 1u;
                }
            }
            old_dist[3] = old_dist[2];
            old_dist[2] = old_dist[1];
            old_dist[1] = old_dist[0];
            old_dist[0] = dist;
            old_len = mlen;

            if (dist > 0 && dist <= RAR_WIN_SIZE) {
                for (uint32_t k = 0; k < mlen && opos < cap; k++) {
                    uint8_t b = win[(wpos - dist) & RAR_WIN_MASK];
                    win[wpos++ & RAR_WIN_MASK] = b;
                    out[opos++] = b;
                }
            }
        }
    }

    free(win);
    if (opos == 0 && cap > 0) {
        free(out);
        return -1;
    }
    *out_buf = out;
    *out_len = opos;
    return 0;
}

static uint64_t rar5_vint(const uint8_t *p, size_t len, size_t *used)
{
    uint64_t val = 0;
    size_t i = 0;
    while (i < len && i < 10u) {
        uint8_t b = p[i++];
        val |= ((uint64_t)(b & 0x7Fu)) << (i - 1u) * 7u;
        if ((b & 0x80u) == 0u)
            break;
    }
    *used = i;
    return val;
}

static int rar5_extract_fd(FileJob *j, int fd, uint64_t fsize, const char *arc_path, const char *dest_dir)
{
    uint64_t off = 8;
    uint64_t carry = 0;
    int result = FO_OK;
    int saw_file = 0;

    while (off + 4 <= fsize) {
        if (job_cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        uint8_t hdr_buf[64];
        size_t peek = (size_t)((fsize - off) > sizeof hdr_buf ? sizeof hdr_buf : (fsize - off));
        if (read_exact_fd(fd, off, hdr_buf, peek) != 0) {
            job_note_error(j, "read error", arc_path);
            result = FO_ERR_IO;
            break;
        }
        size_t u1 = 0, u2 = 0, u3 = 0;
        uint64_t h_size = rar5_vint(hdr_buf + 4, peek - 4, &u1);
        uint64_t h_type = rar5_vint(hdr_buf + 4 + u1, peek - 4 - u1, &u2);
        uint64_t h_flags = rar5_vint(hdr_buf + 4 + u1 + u2, peek - 4 - u1 - u2, &u3);
        uint64_t body_start = off + 4 + u1;
        uint64_t next_off = body_start + h_size;
        if (h_size == 0 || next_off > fsize)
            break;

        uint64_t data_size = 0;
        if (h_flags & 0x0002u) {
            size_t pos_in_hdr = (size_t)(u2 + u3);
            if (pos_in_hdr < peek - 4) {
                size_t u4 = 0;
                data_size = rar5_vint(hdr_buf + 4 + pos_in_hdr, peek - 4 - pos_in_hdr, &u4);
            }
        }

        if (h_type == 2u && next_off + data_size <= fsize) {
            saw_file = 1;
            uint8_t *fbody = (uint8_t *)malloc((size_t)h_size + 1u);
            if (fbody && read_exact_fd(fd, body_start, fbody, (size_t)h_size) == 0) {
                size_t p = u2 + u3;
                size_t used = 0;
                uint64_t f_flags = rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;
                uint64_t unp_sz = rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;
                (void)rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;
                if (f_flags & 0x0001u) { p += 4; }
                uint64_t comp_info = rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;
                (void)rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;
                uint64_t name_len = rar5_vint(fbody + p, (size_t)h_size - p, &used); p += used;

                if (name_len > 0 && name_len < FO_NAME && p + (size_t)name_len <= (size_t)h_size) {
                    char fname[FO_NAME];
                    memcpy(fname, fbody + p, (size_t)name_len);
                    fname[name_len] = 0;
                    int is_dir = (f_flags & 0x0002u) ? 1 : 0;
                    int method_code = (int)((comp_info >> 7) & 0x07u);
                    job_set_current(j, arc_base_name(fname));
                    char target[FO_PATH];
                    if (prepare_target(j, dest_dir, fname, is_dir, target, sizeof target) == FO_OK && !is_dir) {
                        if (method_code == 0 && data_size <= MAX_STREAM_MEM) {
                            uint8_t *dbuf = (uint8_t *)malloc((size_t)(data_size ? data_size : 1u));
                            if (dbuf && read_exact_fd(fd, next_off, dbuf, (size_t)data_size) == 0) {
                                int wrc = write_buffer_to_file(j, target, dbuf, (size_t)data_size, &carry);
                                if (wrc == FO_ERR_CANCEL) {
                                    free(dbuf);
                                    free(fbody);
                                    result = FO_ERR_CANCEL;
                                    break;
                                }
                            }
                            free(dbuf);
                        } else if (unp_sz == 0) {
                            int wrc = write_buffer_to_file(j, target, (const uint8_t *)"", 0, &carry);
                            if (wrc == FO_ERR_CANCEL) {
                                free(fbody);
                                result = FO_ERR_CANCEL;
                                break;
                            }
                        } else {
                            job_note_error(j, "RAR5 compressed unsupported", fname);
                        }
                    }
                }
            }
            free(fbody);
        }

        off = next_off + data_size;
        if (h_type == 5u)
            break;
    }

    if (result == FO_OK && !saw_file) {
        job_note_error(j, "no entries in RAR5", arc_path);
        return FO_ERR_ARC;
    }
    return result;
}

int arc_codec_extract_rar(FileJob *j, const char *arc_path, const char *dest_dir)
{
    int fd = open(arc_path, O_RDONLY);
    if (fd < 0) {
        job_note_error(j, "cannot open", arc_path);
        return FO_ERR_IO;
    }

    struct stat st;
    if (fstat(fd, &st) != 0 || st.st_size < 7) {
        close(fd);
        job_note_error(j, "invalid rar file", arc_path);
        return FO_ERR_ARC;
    }

    uint8_t sig[8];
    if (read_exact_fd(fd, 0, sig, 8) != 0) {
        close(fd);
        job_note_error(j, "read error", arc_path);
        return FO_ERR_IO;
    }

    static const uint8_t rar4_sig[7] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x00 };
    static const uint8_t rar5_sig[8] = { 0x52, 0x61, 0x72, 0x21, 0x1A, 0x07, 0x01, 0x00 };

    if (fo_mkdirs(dest_dir) != FO_OK) {
        close(fd);
        job_note_error(j, "cannot create folder", dest_dir);
        return FO_ERR_IO;
    }

    uint64_t fsize = (uint64_t)st.st_size;
    if (memcmp(sig, rar5_sig, 8) == 0) {
        int r5 = rar5_extract_fd(j, fd, fsize, arc_path, dest_dir);
        close(fd);
        return r5;
    }

    if (memcmp(sig, rar4_sig, 7) != 0) {
        close(fd);
        job_note_error(j, "bad rar signature", arc_path);
        return FO_ERR_ARC;
    }

    uint64_t off = 7;
    uint64_t carry = 0;
    uint64_t total_unp = 0;
    int result = FO_OK;

    {
        uint64_t scan = 7;
        while (scan + 7 <= fsize) {
            uint8_t bh[7];
            if (read_exact_fd(fd, scan, bh, 7) != 0)
                break;
            uint16_t h_flags = (uint16_t)(bh[3] | ((uint16_t)bh[4] << 8));
            uint16_t h_size = (uint16_t)(bh[5] | ((uint16_t)bh[6] << 8));
            uint8_t h_type = bh[2];
            if (h_size < 7 || scan + h_size > fsize)
                break;
            uint64_t add_size = 0;
            if (h_flags & 0x8000u) {
                if (scan + h_size + 4 > fsize)
                    break;
                uint8_t extra[4];
                if (read_exact_fd(fd, scan + h_size, extra, 4) != 0)
                    break;
                add_size = rd32_le(extra);
            }
            if (h_type == 0x74u && h_size >= 32) {
                uint8_t fh[25];
                if (read_exact_fd(fd, scan + 7, fh, 25) != 0)
                    break;
                uint64_t pack_size = rd32_le(fh);
                uint64_t unp_size = rd32_le(fh + 4);
                uint64_t data_off = scan + h_size;
                if (h_flags & 0x0100u) {
                    if (data_off + 16 > fsize)
                        break;
                    uint8_t sz64[16];
                    if (read_exact_fd(fd, data_off, sz64, 16) != 0)
                        break;
                    pack_size = (pack_size & 0xFFFFFFFFull) | ((uint64_t)rd32_le(sz64) << 32);
                    unp_size = (unp_size & 0xFFFFFFFFull) | ((uint64_t)rd32_le(sz64 + 4) << 32);
                    data_off += 8;
                } else if (add_size > 0) {
                    pack_size = (pack_size & 0xFFFFFFFFull) | (add_size << 32);
                }
                total_unp += unp_size;
                scan = data_off + pack_size;
                continue;
            }
            scan += (uint64_t)h_size + add_size;
            if (h_type == 0x7Bu)
                break;
        }
    }

    uint64_t tk = (total_unp + 1023u) >> 10;
    pthread_mutex_lock(&j->lock);
    j->total_kb = tk > 0xFFFFFFFFu ? 0xFFFFFFFFu : (uint32_t)tk;
    pthread_mutex_unlock(&j->lock);

    while (off + 7 <= fsize) {
        if (job_cancelled(j)) {
            result = FO_ERR_CANCEL;
            break;
        }
        uint8_t bh[7];
        if (read_exact_fd(fd, off, bh, 7) != 0) {
            job_note_error(j, "read error", arc_path);
            result = FO_ERR_IO;
            break;
        }
        uint16_t h_flags = (uint16_t)(bh[3] | ((uint16_t)bh[4] << 8));
        uint16_t h_size = (uint16_t)(bh[5] | ((uint16_t)bh[6] << 8));
        uint8_t h_type = bh[2];
        if (h_size < 7 || off + h_size > fsize)
            break;

        uint64_t add_size = 0;
        if (h_flags & 0x8000u) {
            if (off + h_size + 4 > fsize)
                break;
            uint8_t extra[4];
            if (read_exact_fd(fd, off + h_size, extra, 4) != 0) {
                result = FO_ERR_IO;
                break;
            }
            add_size = rd32_le(extra);
        }

        if (h_type == 0x74u && h_size >= 32) {
            uint8_t fh[25];
            if (read_exact_fd(fd, off + 7, fh, 25) != 0) {
                result = FO_ERR_IO;
                break;
            }
            uint64_t pack_size = rd32_le(fh);
            uint64_t unp_size = rd32_le(fh + 4);
            uint8_t method = fh[18];
            uint16_t name_size = (uint16_t)(fh[19] | ((uint16_t)fh[20] << 8));
            uint64_t data_off = off + h_size;

            if (h_flags & 0x0100u) {
                if (data_off + 16 > fsize)
                    break;
                uint8_t sz64[16];
                if (read_exact_fd(fd, data_off, sz64, 16) != 0) {
                    result = FO_ERR_IO;
                    break;
                }
                pack_size = (pack_size & 0xFFFFFFFFull) | ((uint64_t)rd32_le(sz64) << 32);
                unp_size = (unp_size & 0xFFFFFFFFull) | ((uint64_t)rd32_le(sz64 + 4) << 32);
                data_off += 8;
            } else if (add_size > 0) {
                pack_size = (pack_size & 0xFFFFFFFFull) | (add_size << 32);
            }

            uint64_t name_off = off + 32;
            if (name_size > 0 && name_size < FO_NAME && name_off + name_size <= off + h_size) {
                char name_buf[FO_NAME];
                if (read_exact_fd(fd, name_off, name_buf, name_size) == 0) {
                    name_buf[name_size] = 0;
                    for (uint16_t k = 0; k < name_size; k++) {
                        if (name_buf[k] == '\0') {
                            name_buf[k] = '\0';
                            break;
                        }
                    }
                    int is_dir = ((h_flags & 0x00E0u) == 0x00E0u) ? 1 : 0;
                    job_set_current(j, arc_base_name(name_buf));
                    char target[FO_PATH];
                    if (prepare_target(j, dest_dir, name_buf, is_dir, target, sizeof target) == FO_OK && !is_dir) {
                        if (method == 0x30u) {
                            if (pack_size <= MAX_STREAM_MEM && data_off + pack_size <= fsize) {
                                uint8_t *dbuf = (uint8_t *)malloc((size_t)(pack_size ? pack_size : 1u));
                                if (dbuf && read_exact_fd(fd, data_off, dbuf, (size_t)pack_size) == 0) {
                                    int wrc = write_buffer_to_file(j, target, dbuf, (size_t)pack_size, &carry);
                                    if (wrc == FO_ERR_CANCEL) {
                                        free(dbuf);
                                        result = FO_ERR_CANCEL;
                                        break;
                                    }
                                }
                                free(dbuf);
                            }
                        } else if (method >= 0x31u && method <= 0x35u) {
                            if (pack_size <= MAX_STREAM_MEM && unp_size <= MAX_STREAM_MEM &&
                                data_off + pack_size <= fsize) {
                                uint8_t *pbuf = (uint8_t *)malloc((size_t)(pack_size ? pack_size : 1u));
                                uint8_t *ubuf = NULL;
                                size_t ulen = 0;
                                if (pbuf && read_exact_fd(fd, data_off, pbuf, (size_t)pack_size) == 0 &&
                                    rar4_decode_lzss_huff(pbuf, (size_t)pack_size, unp_size, &ubuf, &ulen) == 0) {
                                    int wrc = write_buffer_to_file(j, target, ubuf, ulen, &carry);
                                    if (wrc == FO_ERR_CANCEL) {
                                        free(ubuf);
                                        free(pbuf);
                                        result = FO_ERR_CANCEL;
                                        break;
                                    }
                                } else {
                                    job_note_error(j, "RAR compressed stream error", name_buf);
                                    unlink(target);
                                }
                                free(ubuf);
                                free(pbuf);
                            }
                        } else {
                            job_note_error(j, "RAR method unsupported", name_buf);
                        }
                    }
                }
            }
            off = data_off + pack_size;
            continue;
        }

        off += (uint64_t)h_size + add_size;
        if (h_type == 0x7Bu)
            break;
    }

    close(fd);
    return result;
}
