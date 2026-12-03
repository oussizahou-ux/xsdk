/* sevenzip: reads .7z archives (LZMA, LZMA2, copy, with the x86 and delta filters), which is what 7-Zip makes by
 * default. Everything is extracted in order, folder by folder, as the format's solid blocks require. */
#ifndef SEVENZIP_H
#define SEVENZIP_H

#include <stdint.h>
#include <stddef.h>

#include "zipcore.h"

#ifdef __cplusplus
extern "C" {
#endif

enum {
    SZ_OK = 0,
    SZ_ERR_IO = -1,
    SZ_ERR_FORMAT = -2,
    SZ_ERR_UNSUPPORTED = -3,
    SZ_ERR_CRC = -4,
    SZ_ERR_DATA = -5,
    SZ_ERR_SINK = -6,
    SZ_ERR_NOMEM = -7,
    SZ_ERR_ENCRYPTED = -8,
    SZ_ERR_CANCEL = -9
};

typedef struct {
    const char *name;           /* UTF-8, with '/' between folders */
    int is_dir;
    int has_stream;             /* false for folders and empty files */
    uint64_t size;
    uint32_t crc;
    int crc_defined;
    uint32_t folder;            /* which solid block, when it has a stream */
} SzFile;

typedef struct SzFolder SzFolder;

typedef struct {
    zc_source src;
    char password[256];          /* UTF-8, as typed */
    int has_password;
    uint32_t file_count;
    SzFile *files;
    char *name_pool;
    uint32_t folder_count;
    SzFolder *folders;
    uint64_t *pack_sizes;
    uint64_t pack_pos;          /* offset of the packed streams, from the end of the 32-byte signature header */
    uint64_t total_size;        /* bytes of every file together */
    char detail[96];            /* what is unsupported, in words */
} SzArchive;

/* What the extractor does with each file. begin may return non-zero to skip the file (its bytes are dropped);
 * end gets SZ_OK, or why this file failed. */
typedef struct {
    int (*begin)(void *ctx, const SzFile *f);
    int (*write)(void *ctx, const uint8_t *data, uint32_t len);
    int (*end)(void *ctx, const SzFile *f, int status);
} SzSink;

int sz_open(SzArchive *a, const zc_source *src);
/* password: UTF-8, NULL for none (needed for encrypted contents or an encrypted header) */
int sz_open_pw(SzArchive *a, const zc_source *src, const char *password);
/* password: UTF-8, NULL for none (needed for encrypted contents or an encrypted header) */
int sz_open_pw(SzArchive *a, const zc_source *src, const char *password);
void sz_close(SzArchive *a);
/* Runs through every file in order; *cancel (if given) set to non-zero stops it. Returns SZ_OK even when single
 * files failed (end() told the caller), or the error that stopped everything. */
int sz_extract(SzArchive *a, const SzSink *sink, void *ctx, const volatile int *cancel);
const char *sz_strerror(int code);

#ifdef __cplusplus
}
#endif
#endif
