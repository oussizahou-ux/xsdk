#include "net_http.h"

#include <netdb.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

#include "update_http.h"

static int connect_to(const char *host, const char *port)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, port, &hints, &res) != 0 || !res) return -1;
    const int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return -1; }
    struct timeval limit = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) { close(fd); freeaddrinfo(res); return -1; }
    freeaddrinfo(res);
    return fd;
}

/* one request. Returns the status or an error; on a redirect fills next. */
static int one_request(const char *url, NetBodyFn sink, void *ctx, char *next, size_t next_cap)
{
    if (strncasecmp(url, "http://", 7) != 0) return strncasecmp(url, "https://", 8) == 0 ? -8 : -1;
    char host[128], path[512];
    const char *p = url + 7;
    const char *slash = strchr(p, '/');
    size_t hl = slash ? (size_t)(slash - p) : strlen(p);
    const char *colon = memchr(p, ':', hl);
    char port[8] = "80";
    if (colon) {
        const size_t pl = hl - (size_t)(colon - p) - 1;
        if (pl == 0 || pl >= sizeof port) return -1;
        memcpy(port, colon + 1, pl);
        port[pl] = 0;
        hl = (size_t)(colon - p);
    }
    if (hl == 0 || hl >= sizeof host) return -1;
    memcpy(host, p, hl);
    host[hl] = 0;
    snprintf(path, sizeof path, "%s", slash ? slash : "/");

    const int fd = connect_to(host, port);
    if (fd < 0) return -2;
    char req[1024];
    const int rl = snprintf(req, sizeof req,
        "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: FILES-oussi\r\nConnection: close\r\n\r\n", path, host);
    int rc = -2;
    if (send(fd, req, (size_t)rl, 0) != rl) goto done;

    char head[8192];
    size_t have = 0, head_end = 0;
    int got_head = 0;
    while (!got_head) {
        if (have >= sizeof head - 1) { rc = -2; goto done; }
        const ssize_t n = recv(fd, head + have, sizeof head - 1 - have, 0);
        if (n <= 0) { rc = -2; goto done; }
        have += (size_t)n;
        head[have] = 0;
        const char *blank = strstr(head, "\r\n\r\n");
        if (blank) { got_head = 1; head_end = (size_t)(blank + 4 - head); }
    }
    HttpHead h;
    if (http_parse_head(head, head_end, &h) != 0) { rc = -2; goto done; }
    if (http_is_redirect(h.status)) {
        if (strncasecmp(h.location, "http://", 7) == 0) { snprintf(next, next_cap, "%s", h.location); rc = -10; }
        else if (strncasecmp(h.location, "https://", 8) == 0) rc = -8;
        else rc = -1;
        goto done;
    }
    if (h.status != 200) { rc = h.status; goto done; }
    if (h.chunked) { rc = -5; goto done; }

    size_t total = have - head_end;
    if (total > 0 && sink(ctx, (const uint8_t *)head + head_end, total) != 0) { rc = -7; goto done; }
    uint8_t buf[4096];
    for (;;) {
        const ssize_t n = recv(fd, buf, sizeof buf, 0);
        if (n == 0) break;
        if (n < 0) { rc = -2; goto done; }
        if (sink(ctx, buf, (size_t)n) != 0) { rc = -7; goto done; }
        total += (size_t)n;
    }
    if (h.content_length >= 0 && (long)total != h.content_length) { rc = -4; goto done; }
    rc = 200;
done:
    close(fd);
    return rc;
}

int net_http_get(const char *url, NetBodyFn sink, void *ctx)
{
    char cur[512], next[512];
    snprintf(cur, sizeof cur, "%s", url);
    for (int hop = 0; hop < 6; hop++) {
        const int rc = one_request(cur, sink, ctx, next, sizeof next);
        if (rc != -10) return rc;
        snprintf(cur, sizeof cur, "%s", next);
    }
    return -6;
}
