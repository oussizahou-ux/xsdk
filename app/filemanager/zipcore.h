/* zipcore: small, portable ZIP reader (stored + deflate), no OS dependencies.
 * All file access goes through a read callback; output goes through a sink
 * callback, so the same code runs on the PC (tests) and on the Xbox 360. */
#ifndef ZIPCORE_H
#define ZIPCORE_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    ZC_OK = 0,
    ZC_ERR_IO = -1,
    ZC_ERR_FORMAT = -2,
    ZC_ERR_UNSUPPORTED = -3,
    ZC_ERR_CRC = -4,
    ZC_ERR_DATA = -5,
    ZC_ERR_SINK = -6,
    ZC_ERR_NOMEM = -7,
    ZC_ERR_PATH = -8,
    ZC_ERR_PASSWORD = -9,     /* the file is protected and no password was given */
    ZC_ERR_BADPASS = -10      /* the password is wrong */
};

/* Read len bytes at absolute offset; return 0 on success. */
typedef struct {
    int (*read)(void *ctx, uint64_t offset, void *buf, uint32_t len);
    void *ctx;
    uint64_t size;
} zc_source;

typedef struct {
    char name[512];
    uint32_t flags;
    uint32_t method;        /* 0 = stored, 8 = deflate */
    uint32_t crc32;
    uint32_t comp_size;
    uint32_t uncomp_size;
    uint32_t local_offset;
    uint16_t mod_time;
    int is_dir;
} zc_entry;

typedef struct {
    zc_source src;
    uint32_t count;         /* entries in the archive */
    uint32_t cd_offset;
    uint32_t cd_size;
    uint32_t cur_off;       /* iterator position inside the central directory */
    uint32_t cur_idx;
} zc_archive;

/* Receives extracted bytes in order. Return 0 to continue, non-zero to abort. */
typedef int (*zc_sink)(void *ctx, const uint8_t *data, uint32_t len);

int zc_open(zc_archive *a, const zc_source *src);
void zc_rewind(zc_archive *a);
/* Returns 1 and fills e, 0 at the end of the archive, or a negative error. */
int zc_next(zc_archive *a, zc_entry *e);
/* Decompress one entry into the sink; verifies size and CRC-32. */
int zc_extract(zc_archive *a, const zc_entry *e, zc_sink sink, void *sink_ctx);
/* decodes a raw deflate stream (gzip data): see zipcore.c */
int zc_inflate_raw(const zc_source *src, uint64_t offset, uint32_t comp_size, uint32_t uncomp_size, zc_sink sink, void *sink_ctx);
/* Same, for a protected entry (ZipCrypto); password is a NUL-terminated string, NULL for none. */
int zc_extract_pw(zc_archive *a, const zc_entry *e, zc_sink sink, void *sink_ctx, const char *password);
/* 1 if the entry name is a safe relative path (no "..", no leading slash, no drive). */
int zc_safe_path(const char *name);
const char *zc_strerror(int code);
/* CRC-32 (the zip and 7z one) of n more bytes; start from 0. */
uint32_t zc_crc32(uint32_t crc, const uint8_t *data, uint32_t n);

#ifdef __cplusplus
}
#endif
#endif
