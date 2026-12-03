/* zipwrite: writes a ZIP file with files stored (no compression). Streams out as it goes: nothing is kept in
 * memory except the table of entries for the central directory. */
#ifndef ZIPWRITE_H
#define ZIPWRITE_H

#include <stdint.h>
#include <stdio.h>

#ifdef __cplusplus
extern "C" {
#endif

enum { ZW_OK = 0, ZW_ERR_IO = -1, ZW_ERR_NOMEM = -2, ZW_ERR_LIMIT = -3 };

typedef struct {
    int (*write)(void *ctx, const uint8_t *data, uint32_t len);   /* 0 on success */
    void *ctx;
    uint64_t pos;               /* bytes written so far */
    struct ZwEntry *entries;
    uint32_t count, cap;
    int open_entry;             /* a file is being written */
    uint32_t crc;
    uint64_t size;
    uint64_t local_at;          /* offset of the current entry's local header */
    char name[512];
    uint16_t dos_time, dos_date;
} ZipWriter;

int zw_begin(ZipWriter *z, int (*write)(void *, const uint8_t *, uint32_t), void *ctx);
/* name: a path inside the archive, with '/' between folders; a name ending in '/' is a folder. */
int zw_add_file_start(ZipWriter *z, const char *name);
int zw_add_data(ZipWriter *z, const uint8_t *data, uint32_t len);
int zw_add_file_end(ZipWriter *z);
int zw_add_dir(ZipWriter *z, const char *name);
int zw_finish(ZipWriter *z);     /* writes the central directory and the end record */
void zw_free(ZipWriter *z);

#ifdef __cplusplus
}
#endif
#endif
