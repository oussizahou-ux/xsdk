#include "zipwrite.h"

#include <stdlib.h>
#include <string.h>

#include "zipcore.h"

struct ZwEntry {
    char *name;
    uint32_t crc, size;
    uint64_t local_at;
    int is_dir;
};

static int put(ZipWriter *z, const uint8_t *d, uint32_t n)
{
    if (n == 0)
        return ZW_OK;
    if (z->write(z->ctx, d, n) != 0)
        return ZW_ERR_IO;
    z->pos += n;
    return ZW_OK;
}

static int put16(ZipWriter *z, uint32_t v)
{
    uint8_t b[2] = { (uint8_t)v, (uint8_t)(v >> 8) };
    return put(z, b, 2);
}

static int put32(ZipWriter *z, uint32_t v)
{
    uint8_t b[4] = { (uint8_t)v, (uint8_t)(v >> 8), (uint8_t)(v >> 16), (uint8_t)(v >> 24) };
    return put(z, b, 4);
}

int zw_begin(ZipWriter *z, int (*write)(void *, const uint8_t *, uint32_t), void *ctx)
{
    memset(z, 0, sizeof *z);
    z->write = write;
    z->ctx = ctx;
    z->dos_time = 0;
    z->dos_date = (1 << 5) | 1;          /* 1980-01-01 */
    return ZW_OK;
}

static int grow(ZipWriter *z)
{
    if (z->count < z->cap)
        return ZW_OK;
    uint32_t cap = z->cap ? z->cap * 2 : 64;
    struct ZwEntry *e = (struct ZwEntry *)realloc(z->entries, cap * sizeof *e);
    if (!e)
        return ZW_ERR_NOMEM;
    z->entries = e;
    z->cap = cap;
    return ZW_OK;
}

static int local_header(ZipWriter *z, const char *name)
{
    uint32_t nlen = (uint32_t)strlen(name);
    /* sizes and CRC come after the data (flag bit 3), so the header can be written before the file is read */
    int rc = put32(z, 0x04034b50u);
    if (rc) return rc;
    put16(z, 20);                        /* version needed */
    put16(z, 0x0808);                    /* bit 3: data descriptor; bit 11: UTF-8 names */
    put16(z, 0);                         /* stored */
    put16(z, z->dos_time);
    put16(z, z->dos_date);
    put32(z, 0);                         /* crc, sizes: in the data descriptor */
    put32(z, 0);
    put32(z, 0);
    put16(z, nlen);
    put16(z, 0);
    return put(z, (const uint8_t *)name, nlen);
}

static int add_entry(ZipWriter *z, const char *name, int is_dir, uint64_t at, uint32_t crc, uint32_t size)
{
    int rc = grow(z);
    if (rc)
        return rc;
    struct ZwEntry *e = &z->entries[z->count];
    e->name = strdup(name);
    if (!e->name)
        return ZW_ERR_NOMEM;
    e->is_dir = is_dir;
    e->local_at = at;
    e->crc = crc;
    e->size = size;
    z->count++;
    return ZW_OK;
}

int zw_add_dir(ZipWriter *z, const char *name)
{
    char n[512];
    snprintf(n, sizeof n, "%s%s", name, (name[strlen(name) - 1] == '/') ? "" : "/");
    uint64_t at = z->pos;
    int rc = local_header(z, n);
    if (rc)
        return rc;
    /* a folder has no data: its descriptor still follows, as the flags say */
    put32(z, 0x08074b50u);
    put32(z, 0);
    put32(z, 0);
    put32(z, 0);
    return add_entry(z, n, 1, at, 0, 0);
}

int zw_add_file_start(ZipWriter *z, const char *name)
{
    if (z->open_entry)
        return ZW_ERR_LIMIT;
    snprintf(z->name, sizeof z->name, "%s", name);
    z->local_at = z->pos;
    z->crc = 0;
    z->size = 0;
    z->open_entry = 1;
    return local_header(z, z->name);
}

int zw_add_data(ZipWriter *z, const uint8_t *data, uint32_t len)
{
    if (!z->open_entry)
        return ZW_ERR_LIMIT;
    if (z->size + len < z->size)
        return ZW_ERR_LIMIT;
    z->crc = zc_crc32(z->crc, data, len);
    z->size += len;
    return put(z, data, len);
}

int zw_add_file_end(ZipWriter *z)
{
    if (!z->open_entry)
        return ZW_ERR_LIMIT;
    put32(z, 0x08074b50u);
    put32(z, z->crc);
    put32(z, (uint32_t)z->size);
    put32(z, (uint32_t)z->size);
    z->open_entry = 0;
    return add_entry(z, z->name, 0, z->local_at, z->crc, (uint32_t)z->size);
}

int zw_finish(ZipWriter *z)
{
    uint64_t cd_at = z->pos;
    for (uint32_t i = 0; i < z->count; i++) {
        struct ZwEntry *e = &z->entries[i];
        uint32_t nlen = (uint32_t)strlen(e->name);
        put32(z, 0x02014b50u);
        put16(z, 20);                    /* made by */
        put16(z, 20);                    /* needed */
        put16(z, 0x0808);
        put16(z, 0);
        put16(z, z->dos_time);
        put16(z, z->dos_date);
        put32(z, e->crc);
        put32(z, e->size);
        put32(z, e->size);
        put16(z, nlen);
        put16(z, 0);                     /* extra */
        put16(z, 0);                     /* comment */
        put16(z, 0);                     /* disk */
        put16(z, 0);                     /* internal attributes */
        put32(z, e->is_dir ? 0x10u : 0x20u);   /* external attributes: folder or archive */
        put32(z, (uint32_t)e->local_at);
        put(z, (const uint8_t *)e->name, nlen);
    }
    uint64_t cd_size = z->pos - cd_at;
    put32(z, 0x06054b50u);
    put16(z, 0);
    put16(z, 0);
    put16(z, (uint32_t)z->count);
    put16(z, (uint32_t)z->count);
    put32(z, (uint32_t)cd_size);
    put32(z, (uint32_t)cd_at);
    return put16(z, 0);
}

void zw_free(ZipWriter *z)
{
    for (uint32_t i = 0; i < z->count; i++)
        free(z->entries[i].name);
    free(z->entries);
    memset(z, 0, sizeof *z);
}
