#include "gzip_x.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "zipcore.h"

typedef struct { FILE *f; } Src;

static int src_read(void *ctx, uint64_t off, void *buf, uint32_t len)
{
    Src *s = ctx;
    if (fseek(s->f, (long)off, SEEK_SET) != 0) return -1;
    return fread(buf, 1, len, s->f) == len ? 0 : -1;
}

typedef struct { FILE *out; } Out;

static int sink_write(void *ctx, const uint8_t *data, uint32_t len)
{
    Out *o = ctx;
    return fwrite(data, 1, len, o->out) == len ? 0 : 1;
}

static long read_zstr(FILE *f)            /* skips a zero-terminated string; returns 0 on success */
{
    int c;
    do { c = fgetc(f); } while (c != EOF && c != 0);
    return c == 0 ? 0 : -1;
}

int gz_to_file(const char *gz_path, const char *out_path)
{
    FILE *f = fopen(gz_path, "rb");
    if (!f) return -1;
    unsigned char h[10];
    if (fread(h, 1, 10, f) != 10) { fclose(f); return -2; }
    if (h[0] != 0x1f || h[1] != 0x8b || h[2] != 8) { fclose(f); return -2; }
    const unsigned flg = h[3];
    if (flg & 4) {                                   /* FEXTRA */
        unsigned char xl[2];
        if (fread(xl, 1, 2, f) != 2) { fclose(f); return -4; }
        if (fseek(f, (long)(xl[0] | (xl[1] << 8)), SEEK_CUR) != 0) { fclose(f); return -4; }
    }
    if ((flg & 8) && read_zstr(f) != 0) { fclose(f); return -4; }   /* FNAME */
    if ((flg & 16) && read_zstr(f) != 0) { fclose(f); return -4; }  /* FCOMMENT */
    if (flg & 2) {                                   /* FHCRC */
        if (fseek(f, 2, SEEK_CUR) != 0) { fclose(f); return -4; }
    }
    const long data_off = ftell(f);
    if (fseek(f, 0, SEEK_END) != 0) { fclose(f); return -4; }
    const long total = ftell(f);
    if (total - data_off < 8) { fclose(f); return -4; }
    unsigned char foot[8];
    if (fseek(f, total - 8, SEEK_SET) != 0 || fread(foot, 1, 8, f) != 8) { fclose(f); return -4; }
    const uint32_t isize = (uint32_t)foot[4] | ((uint32_t)foot[5] << 8) | ((uint32_t)foot[6] << 16) | ((uint32_t)foot[7] << 24);
    Src src = { f };
    zc_source zs = { src_read, &src, (uint64_t)total };
    FILE *o = fopen(out_path, "wb");
    if (!o) { fclose(f); return -3; }
    Out out = { o };
    const int rc = zc_inflate_raw(&zs, (uint64_t)data_off, (uint32_t)(total - data_off - 8), isize, sink_write, &out);
    fclose(o);
    fclose(f);
    if (rc != ZC_OK) { remove(out_path); return -4; }
    return 0;
}
