/* update_tls: fetches an https:// address (following redirects) over Mbed TLS and sockets.
 * Built only with UPDATE_TLS, and needs mbedtls in the build. */
#ifndef UPDATE_TLS_H
#define UPDATE_TLS_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Called with each piece of the body. Return 0 to go on, non-zero to stop. */
typedef int (*UpdateBodyFn)(void *ctx, const uint8_t *data, size_t len);

/* GET an https:// URL. Follows up to 5 redirects. Returns the HTTP status (200 for success), or a negative error:
 * -1 bad URL, -2 network, -3 TLS, -4 the body is shorter or longer than Content-Length, -5 chunked (not supported),
 * -6 too many redirects, -7 the sink refused the data. */
int update_https_get(const char *url, UpdateBodyFn sink, void *ctx);

/* the Mbed TLS code of the last TLS failure (0 when none); shown next to the step code */
extern int update_tls_detail;
extern char update_tls_sample[64];   /* the first bytes of a reply that was not HTTP */

#ifdef __cplusplus
}
#endif
#endif
