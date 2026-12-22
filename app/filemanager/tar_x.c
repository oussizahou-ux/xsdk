#include "tar_x.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BLK 512

static unsigned long octal(const char *p, int n)
{
    unsigned long v = 0;
    for (int i = 0; i < n && p[i]; i++) {
        if (p[i] < '0' || p[i] > '7') { if (p[i] == ' ') continue; break; }
        v = v * 8 + (unsigned long)(p[i] - '0');
    }
    return v;
}

static int checksum_ok(const unsigned char *h)
{
    unsigned long sum = 0;
    for (int i = 0; i < BLK; i++) sum += (i >= 148 && i < 156) ? ' ' : h[i];
    return sum == octal((const char *)h + 148, 8);
}

/* a name is safe when it is relative and has no ".." part */
static int safe_name(const char *n)
{
    if (!n[0] || n[0] == '/' || strchr(n, '\\')) return 0;
    const char *p = n;
    while (*p) {
        const char *e = strchr(p, '/');
        const size_t len = e ? (size_t)(e - p) : strlen(p);
        if (len == 2 && p[0] == '.' && p[1] == '.') return 0;
        if (!e) break;
        p = e + 1;
    }
    return 1;
}

/* the "path=" record of a PAX header (length, space, "key=value\n") */
static int pax_path(const unsigned char *data, unsigned long len, char *out, size_t cap)
{
    unsigned long i = 0;
    while (i < len) {
        unsigned long rec = 0;
        while (i < len && data[i] >= '0' && data[i] <= '9') rec = rec * 10 + (data[i++] - '0');
        if (rec == 0 || i >= len || rec > len - (i - 0) + 64) return 0;
        const unsigned long start = i;
        while (i < len && data[i] != ' ') i++;
        i++;
        if (i + 5 <= len && memcmp(data + i, "path=", 5) == 0) {
            const unsigned long vs = i + 5;
            unsigned long ve = vs;
            while (ve < len && data[ve] != '\n') ve++;
            if (ve - vs >= cap) return 0;
            memcpy(out, data + vs, ve - vs);
            out[ve - vs] = 0;
            return 1;
        }
        i = start + rec;
    }
    return 0;
}

static int make_parents(const char *path, int (*mkdirs)(const char *))
{
    if (!mkdirs) return 0;
    char tmp[2048];
    snprintf(tmp, sizeof tmp, "%s", path);
    /* every folder on the way is created, from the top down (the ones that exist are fine) */
    for (char *p = strchr(tmp, '/'); p; p = strchr(p + 1, '/')) {
        *p = 0;
        if (mkdirs(tmp) != 0) return -3;
        *p = '/';
    }
    return 0;
}

int tar_extract(const char *tar_path, const char *dest_dir, int (*mkdirs)(const char *path))
{
    FILE *f = fopen(tar_path, "rb");
    if (!f) return -1;
    if (mkdirs && mkdirs(dest_dir) != 0) { fclose(f); return -3; }
    unsigned char h[BLK];
    char long_name[1024] = "";
    char pax_name[1024] = "";
    int rc = 0;
    for (;;) {
        const size_t got = fread(h, 1, BLK, f);
        if (got == 0) break;                          /* end of file without the two zero blocks */
        if (got != BLK) { rc = -4; break; }
        int zero = 1;
        for (int i = 0; i < BLK; i++) if (h[i]) { zero = 0; break; }
        if (zero) break;                              /* the end of the archive */
        if (!checksum_ok(h)) { rc = -4; break; }
        const unsigned long size = octal((const char *)h + 124, 12);
        const unsigned char type = h[156];
        const unsigned long padded = (size + BLK - 1) / BLK * BLK;
        if (type == 'L' || type == 'x') {             /* long name or PAX header: the next entry's name */
            unsigned char *data = malloc(padded ? padded : 1);
            if (!data || fread(data, 1, padded, f) != padded) { free(data); rc = -4; break; }
            if (type == 'L') {
                const size_t n = size < sizeof long_name - 1 ? (size_t)size : sizeof long_name - 1;
                memcpy(long_name, data, n);
                long_name[n] = 0;
            } else if (!pax_path(data, size, pax_name, sizeof pax_name)) {
                pax_name[0] = 0;
            }
            free(data);
            continue;
        }
        char name[1024];
        if (pax_name[0]) {
            snprintf(name, sizeof name, "%s", pax_name);
        } else if (long_name[0]) {
            snprintf(name, sizeof name, "%s", long_name);
        } else {
            char prefix[156];
            snprintf(prefix, sizeof prefix, "%.155s", (const char *)h + 345);
            if (prefix[0] && h[257] == 'u')
                snprintf(name, sizeof name, "%s/%.100s", prefix, (const char *)h);
            else
                snprintf(name, sizeof name, "%.100s", (const char *)h);
        }
        long_name[0] = 0;
        pax_name[0] = 0;
        size_t nl = strlen(name);
        while (nl > 1 && name[nl - 1] == '/') name[--nl] = 0;   /* folders are written "name/" */
        if (type == 'g' || type == '2' || type == '1' || type == '3' || type == '4' || type == '6') {
            if (fseek(f, (long)padded, SEEK_CUR) != 0) { rc = -4; break; }   /* skipped: links, devices, globals */
            continue;
        }
        if (!safe_name(name)) { rc = -4; break; }
        char path[2048];
        snprintf(path, sizeof path, "%s/%s", dest_dir, name);
        if (type == '5' || (type == 0 && nl > 0 && name[nl - 1] == '/')) {
            if (mkdirs && mkdirs(path) != 0) { rc = -3; break; }
            continue;
        }
        if (type != '0' && type != 0 && type != '7') {
            if (fseek(f, (long)padded, SEEK_CUR) != 0) { rc = -4; break; }
            continue;
        }
        if (make_parents(path, mkdirs) != 0) { rc = -3; break; }
        FILE *o = fopen(path, "wb");
        if (!o) { rc = -3; break; }
        unsigned long left = size;
        unsigned char buf[8192];
        while (left > 0) {
            const size_t want = left < sizeof buf ? (size_t)left : sizeof buf;
            if (fread(buf, 1, want, f) != want || fwrite(buf, 1, want, o) != want) { rc = -4; break; }
            left -= want;
        }
        fclose(o);
        if (rc) break;
        const unsigned long pad = padded - size;
        if (pad && fseek(f, (long)pad, SEEK_CUR) != 0) { rc = -4; break; }
    }
    fclose(f);
    return rc;
}
