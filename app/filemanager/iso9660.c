#include "iso9660.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SECTOR 2048u
#define MAX_DEPTH 16

typedef struct {
    FILE *img;
    const char *dest;
    int (*mkdirs)(const char *path);
    unsigned char *buf;          /* one sector (or one folder) at a time */
} Iso;

static unsigned le32(const unsigned char *p) { return (unsigned)p[0] | ((unsigned)p[1] << 8) | ((unsigned)p[2] << 16) | ((unsigned)p[3] << 24); }

static int read_at(Iso *s, unsigned long lba, unsigned char *out, size_t bytes)
{
    if (fseek(s->img, (long)(lba * SECTOR), SEEK_SET) != 0) return -1;
    return fread(out, 1, bytes, s->img) == bytes ? 0 : -1;
}

/* a name as the disc has it: "README.TXT;1" -> "README.TXT", and it must be a plain name */
static int clean_name(const unsigned char *raw, unsigned len, char *out, size_t cap)
{
    if (len == 0 || len >= cap) return -1;
    size_t n = 0;
    for (unsigned i = 0; i < len; i++) {
        if (raw[i] == ';') break;
        if (raw[i] == '/' || raw[i] == '\\' || raw[i] < 32) return -1;
        out[n++] = (char)raw[i];
    }
    while (n > 0 && out[n - 1] == '.') n--;     /* "FOLDER." style endings */
    if (n == 0) return -1;
    if (n == 2 && out[0] == '.' && out[1] == '.') return -1;
    out[n] = 0;
    return 0;
}

static int copy_file(Iso *s, unsigned long lba, unsigned long size, const char *path)
{
    FILE *f = fopen(path, "wb");
    if (!f) return -3;
    unsigned long left = size;
    unsigned long pos = lba * SECTOR;
    int rc = 0;
    while (left > 0) {
        const size_t chunk = left > SECTOR * 16 ? SECTOR * 16 : (size_t)left;
        if (fseek(s->img, (long)pos, SEEK_SET) != 0 || fread(s->buf, 1, chunk, s->img) != chunk) { rc = -4; break; }
        if (fwrite(s->buf, 1, chunk, f) != chunk) { rc = -3; break; }
        pos += (unsigned long)chunk;
        left -= (unsigned long)chunk;
    }
    fclose(f);
    return rc;
}

static int walk(Iso *s, unsigned long lba, unsigned long size, const char *folder, int depth)
{
    if (depth > MAX_DEPTH) return -4;
    if (s->mkdirs && folder[0] && s->mkdirs(folder) != 0) return -3;
    unsigned char *dir = malloc(size ? size : 1);
    if (!dir) return -5;
    if (read_at(s, lba, dir, size) != 0) { free(dir); return -4; }
    unsigned long off = 0;
    int rc = 0;
    while (off < size) {
        const unsigned rec = dir[off];
        if (rec == 0) {                          /* the records do not cross a sector: skip the padding */
            off = (off / SECTOR + 1) * SECTOR;
            continue;
        }
        if (rec < 34 || off + rec > size) { rc = -4; break; }
        const unsigned char *r = dir + off;
        const unsigned long elba = le32(r + 2);
        const unsigned long edata = le32(r + 10);
        const unsigned flags = r[25];
        const unsigned nlen = r[32];
        char name[256];
        const int named = (33 + nlen <= rec) ? clean_name(r + 33, nlen, name, sizeof name) : -1;
        const int is_self = (nlen == 1 && (r[33] == 0 || r[33] == 1));   /* "." and ".." */
        if (!is_self) {
            if (named != 0) { rc = -4; break; }
            char path[1024];
            snprintf(path, sizeof path, "%s/%s", folder, name);
            if (flags & 0x02) {
                const int sub = walk(s, elba, edata, path, depth + 1);
                if (sub != 0) { rc = sub; break; }
            } else {
                const int cf = copy_file(s, elba, edata, path);
                if (cf != 0) { rc = cf; break; }
            }
        }
        off += rec;
    }
    free(dir);
    return rc;
}

int iso_extract(const char *iso_path, const char *dest_dir, int (*mkdirs)(const char *path))
{
    Iso s = { NULL, dest_dir, mkdirs, NULL };
    s.img = fopen(iso_path, "rb");
    if (!s.img) return -1;
    s.buf = malloc(SECTOR * 16);
    unsigned char sec[SECTOR];
    int rc = -2;
    /* the volume descriptors start at sector 16; the primary one (type 1) holds the root folder */
    for (unsigned long lba = 16; lba < 16 + 64; lba++) {
        if (read_at(&s, lba, sec, SECTOR) != 0) { rc = -1; break; }
        if (memcmp(sec + 1, "CD001", 5) != 0) { rc = -2; break; }
        if (sec[0] == 255) break;                /* terminator, no primary found */
        if (sec[0] == 1) {
            const unsigned char *root = sec + 156;
            if (!s.buf) { rc = -5; break; }
            rc = walk(&s, le32(root + 2), le32(root + 10), dest_dir, 0);
            break;
        }
    }
    free(s.buf);
    fclose(s.img);
    return rc;
}
