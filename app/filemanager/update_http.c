#include "update_http.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

int http_split_url(const char *url, char *host, size_t host_cap, char *path, size_t path_cap)
{
    if (strncasecmp(url, "https://", 8) != 0)
        return -1;
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    /* a port after the name is dropped: the update is always on 443 */
    const char *colon = memchr(p, ':', hl);
    if (colon) hl = (size_t)(colon - p);
    if (hl == 0 || hl >= host_cap)
        return -1;
    memcpy(host, p, hl);
    host[hl] = 0;
    if (!slash) {
        snprintf(path, path_cap, "/");
    } else {
        snprintf(path, path_cap, "%s", slash);
    }
    return 0;
}

static const char *header_value(const char *head, const char *name, const char *end, size_t *vlen)
{
    const size_t nl = strlen(name);
    const char *line = strstr(head, "\r\n");
    while (line && line < end) {
        line += 2;
        if (line >= end) break;
        if (strncasecmp(line, name, nl) == 0 && line[nl] == ':') {
            const char *v = line + nl + 1;
            while (*v == ' ' || *v == '\t') v++;
            const char *e = memchr(v, '\r', (size_t)(end - v));
            if (!e) e = end;
            *vlen = (size_t)(e - v);
            return v;
        }
        line = memchr(line, '\n', (size_t)(end - line));
        if (line) line = line - 1;   /* so the next "+2" lands on the next line */
    }
    return NULL;
}

int http_parse_head(const char *head, size_t len, HttpHead *out)
{
    memset(out, 0, sizeof *out);
    out->content_length = -1;
    const char *end = head + len;
    /* "HTTP/1.1 302 Found" */
    const char *sp = memchr(head, ' ', len);
    if (!sp || (size_t)(end - sp) < 4 || strncmp(head, "HTTP/", 5) != 0) {
        return -1;
    }
    out->status = atoi(sp + 1);
    if (out->status < 100 || out->status > 599)
        return -1;
    size_t vl = 0;
    const char *v = header_value(head, "Location", end, &vl);
    if (v) {
        if (vl >= sizeof out->location) vl = sizeof out->location - 1;
        memcpy(out->location, v, vl);
        out->location[vl] = 0;
    }
    v = header_value(head, "Content-Length", end, &vl);
    if (v) {
        char tmp[32];
        if (vl >= sizeof tmp) vl = sizeof tmp - 1;
        memcpy(tmp, v, vl);
        tmp[vl] = 0;
        out->content_length = strtol(tmp, NULL, 10);
    }
    v = header_value(head, "Transfer-Encoding", end, &vl);
    if (v && vl >= 7 && strncasecmp(v, "chunked", 7) == 0)
        out->chunked = 1;
    return 0;
}

int http_is_redirect(int status)
{
    return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}
