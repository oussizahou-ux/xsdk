#include "hls_playlist.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* the value of KEY="..." or KEY=... inside an attribute list; returns false if missing */
static bool attr(const char *line, const char *key, char *out, size_t cap)
{
    char pat[64];
    snprintf(pat, sizeof pat, "%s=", key);
    const char *p = line;
    while ((p = strstr(p, pat)) != NULL) {
        if (p == line || p[-1] == ',' || p[-1] == ':') break;
        p++;
    }
    if (!p) return false;
    p += strlen(pat);
    size_t k = 0;
    if (*p == '"') {
        p++;
        while (*p && *p != '"' && k + 1 < cap) out[k++] = *p++;
    } else {
        while (*p && *p != ',' && k + 1 < cap) out[k++] = *p++;
    }
    out[k] = 0;
    return true;
}

/* copies at most cap-1 bytes and always ends the text */
static void copy_to(char *dst, size_t cap, const char *src)
{
    size_t k = strlen(src);
    if (k >= cap) k = cap - 1;
    memcpy(dst, src, k);
    dst[k] = 0;
}

static void trim(char *s)
{
    size_t l = strlen(s);
    while (l > 0 && (s[l - 1] == '\r' || s[l - 1] == '\n' || s[l - 1] == ' ' || s[l - 1] == '\t')) s[--l] = 0;
    char *p = s;
    while (*p == ' ' || *p == '\t') p++;
    if (p != s) memmove(s, p, strlen(p) + 1);
}

bool hls_parse(const char *text, HlsPlaylist *out)
{
    memset(out, 0, sizeof *out);
    if (!text || strncmp(text, "#EXTM3U", 7) != 0) return false;
    char line[1024];
    bool pending_variant = false;      /* the last #EXT-X-STREAM-INF is waiting for its link */
    HlsVariant pv;
    double pending_dur = -1.0;         /* the last #EXTINF is waiting for its link */
    const char *p = text;
    while (*p) {
        size_t k = 0;
        while (*p && *p != '\n' && k + 1 < sizeof line) line[k++] = *p++;
        line[k] = 0;
        while (*p && *p != '\n') p++;
        if (*p == '\n') p++;
        trim(line);
        if (line[0] == 0) continue;
        if (strncmp(line, "#EXT-X-STREAM-INF:", 18) == 0) {
            memset(&pv, 0, sizeof pv);
            char b[32];
            if (attr(line, "BANDWIDTH", b, sizeof b)) pv.bandwidth = atol(b);
            attr(line, "CODECS", pv.codecs, sizeof pv.codecs);
            char res[32];
            if (attr(line, "RESOLUTION", res, sizeof res)) {
                pv.width = atoi(res);
                const char *x = strchr(res, 'x');
                pv.height = x ? atoi(x + 1) : 0;
            }
            out->is_master = true;
            pending_variant = true;
        } else if (strncmp(line, "#EXTINF:", 8) == 0) {
            pending_dur = atof(line + 8);
        } else if (strcmp(line, "#EXT-X-ENDLIST") == 0) {
            out->ended = true;
        } else if (line[0] == '#') {
            /* other tags are not needed here */
        } else {
            if (pending_variant) {
                if (out->variant_count < HLS_MAX) {
                    copy_to(pv.uri, sizeof pv.uri, line);
                    out->variants[out->variant_count++] = pv;
                }
                pending_variant = false;
            } else if (pending_dur >= 0.0) {
                if (out->segment_count < HLS_MAX) {
                    out->segments[out->segment_count].duration = pending_dur;
                    copy_to(out->segments[out->segment_count].uri, HLS_URI, line);
                    out->segment_count++;
                }
                pending_dur = -1.0;
            }
        }
    }
    return true;
}
