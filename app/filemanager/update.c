#include "update.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

#include "crypto.h"

static void trim(char *s)
{
    size_t l = strlen(s);
    while (l && (s[l - 1] == '\r' || s[l - 1] == '\n' || s[l - 1] == ' ' || s[l - 1] == '\t')) s[--l] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

int update_parse(const char *text, UpdateInfo *out)
{
    memset(out, 0, sizeof *out);
    int have_version = 0, have_url = 0, have_sha = 0;
    char line[512];
    const char *p = text;
    while (*p) {
        size_t n = 0;
        while (p[n] && p[n] != '\n' && n < sizeof line - 1) n++;
        memcpy(line, p, n);
        line[n] = 0;
        p += n;
        if (*p == '\n') p++;
        trim(line);
        char *eq = strchr(line, '=');
        if (!eq || line[0] == '#')
            continue;
        *eq = 0;
        char *key = line, *val = eq + 1;
        trim(key);
        trim(val);
        if (!strcmp(key, "version")) { snprintf(out->version, sizeof out->version, "%s", val); have_version = 1; }
        else if (!strcmp(key, "url")) { snprintf(out->url, sizeof out->url, "%s", val); have_url = 1; }
        else if (!strcmp(key, "sha256")) {
            snprintf(out->sha256, sizeof out->sha256, "%s", val);
            for (char *c = out->sha256; *c; c++) *c = (char)tolower((unsigned char)*c);
            have_sha = 1;
        }
        else if (!strcmp(key, "size")) out->size = strtoul(val, NULL, 10);
    }
    return (have_version && have_url && have_sha) ? 0 : -1;
}

/* the numbers of a dotted version, one by one; a missing part counts as 0 */
static int version_part(const char **s)
{
    long v = 0;
    while (**s >= '0' && **s <= '9') { v = v * 10 + (**s - '0'); (*s)++; }
    if (**s == '.') (*s)++;
    return (int)v;
}

int update_newer(const char *remote, const char *local)
{
    const char *a = remote, *b = local;
    for (int i = 0; i < 4; i++) {
        const int x = version_part(&a), y = version_part(&b);
        if (x != y) return x > y;
        if (!*a && !*b) break;
    }
    return 0;
}

int update_hash_file(const char *path, char hex[65])
{
    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    Sha256 s;
    sha256_init(&s);
    uint8_t buf[4096];
    size_t n;
    while ((n = fread(buf, 1, sizeof buf, f)) > 0)
        sha256_update(&s, buf, n);
    fclose(f);
    uint8_t out[32];
    sha256_final(&s, out);
    for (int i = 0; i < 32; i++) snprintf(hex + 2 * i, 3, "%02x", out[i]);
    hex[64] = 0;
    return 0;
}

int update_verify(const char *path, const char *expected_hex)
{
    char got[65];
    if (update_hash_file(path, got) != 0)
        return 0;
    if (strlen(expected_hex) != 64)
        return 0;
    for (int i = 0; i < 64; i++)
        if (tolower((unsigned char)got[i]) != tolower((unsigned char)expected_hex[i]))
            return 0;
    return 1;
}
