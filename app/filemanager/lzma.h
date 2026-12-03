/* lzma: LZMA and LZMA2 decoders and the 7z filters (x86 BCJ, delta), written to be pulled from: ask a stage for n
 * bytes and it reads what it needs from the stage or the file under it. No OS dependency. */
#ifndef LZMA_H
#define LZMA_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    LZ_OK = 0,
    LZ_EOF = 1,            /* the stream ended cleanly (not an error) */
    LZ_ERR_IO = -1,
    LZ_ERR_DATA = -2,
    LZ_ERR_UNSUPPORTED = -3,
    LZ_ERR_NOMEM = -4
};

/* Where the packed bytes come from: len bytes at an offset, return 0 on success. */
typedef int (*lz_read_fn)(void *ctx, uint64_t offset, void *buf, uint32_t len);

typedef struct LzStage LzStage;
struct LzStage {
    /* Fills up to n bytes; *got is how many. Returns LZ_OK, LZ_EOF (with *got possibly 0) or an error. */
    int (*read)(LzStage *self, uint8_t *buf, uint32_t n, uint32_t *got);
    void (*destroy)(LzStage *self);
};

/* A stage that hands out the packed bytes themselves (the "copy" method). */
LzStage *lz_copy_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size);
/* LZMA: props is the five bytes from the 7z header; unpacked_size the exact output size. */
LzStage *lz_lzma_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);
/* LZMA2: props is the one dictionary-size byte. */
LzStage *lz_lzma2_stage(lz_read_fn rd, void *ctx, uint64_t offset, uint64_t packed_size, const uint8_t *props,
    uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);
/* The same decoders, reading their packed bytes from another stage (which they then own). */
LzStage *lz_lzma_stage_on(LzStage *src, uint64_t packed_size, const uint8_t *props, uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);
LzStage *lz_lzma2_stage_on(LzStage *src, uint64_t packed_size, const uint8_t *props, uint32_t props_len, uint64_t unpacked_size, uint32_t max_dict_bytes);
/* Filters that read from another stage. They take ownership of `src`. */
LzStage *lz_bcj_x86_stage(LzStage *src);
LzStage *lz_delta_stage(LzStage *src, uint32_t distance);

/* Why the last lz_*_stage call returned NULL: LZ_ERR_UNSUPPORTED (a dictionary beyond the limit, bad props) or LZ_ERR_NOMEM. */
int lz_last_error(void);

#ifdef __cplusplus
}
#endif
#endif
