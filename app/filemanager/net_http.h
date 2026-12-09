/* net_http: a plain http:// download (no TLS), for direct links such as catbox.moe.
 * Follows up to 5 redirects to other http:// addresses. Returns the HTTP status (200 for success), or a negative error:
 * -1 bad URL, -2 network, -4 the body length does not match Content-Length, -5 chunked (not supported),
 * -6 too many redirects, -7 the sink refused the data, -8 https redirect (not supported here). */
#ifndef NET_HTTP_H
#define NET_HTTP_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef int (*NetBodyFn)(void *ctx, const uint8_t *data, size_t len);
int net_http_get(const char *url, NetBodyFn sink, void *ctx);

#ifdef __cplusplus
}
#endif
#endif
