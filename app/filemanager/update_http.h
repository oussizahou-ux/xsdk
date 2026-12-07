/* update_http: the HTTP part of the update client, with no sockets: URL and response-head parsing. */
#ifndef UPDATE_HTTP_H
#define UPDATE_HTTP_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    int status;            /* 200, 302, ... or 0 if the status line is bad */
    char location[512];    /* the Location header, for redirects */
    long content_length;   /* the Content-Length header, -1 if absent */
    int chunked;           /* 1 if Transfer-Encoding is chunked (not supported yet) */
} HttpHead;

/* Splits an https:// URL. host gets the name (without the port), path the rest (at least "/"). 0 on success, -1 if not https. */
int http_split_url(const char *url, char *host, size_t host_cap, char *path, size_t path_cap);
/* Reads the status, Location, Content-Length and chunked flag from the response head (up to the blank line). 0 on success. */
int http_parse_head(const char *head, size_t len, HttpHead *out);
/* 1 if the status is a redirect with a Location to follow. */
int http_is_redirect(int status);

#ifdef __cplusplus
}
#endif
#endif
