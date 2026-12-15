/* Built with -DUPDATE_TLS. Written against the standard Mbed TLS 2.x API. Not compiled on the PC: it needs the
 * Xbox's socket layer and the mbedtls library, which are only in the console build. */
#ifdef UPDATE_TLS

#include "update_tls.h"

#include <netdb.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

/* the socket error codes of Mbed TLS (its net_sockets.h is not needed here) */
#define UPDATE_NET_SEND_FAILED (-0x004E)
#define UPDATE_NET_RECV_FAILED (-0x004C)

#include "mbedtls/ctr_drbg.h"
#include "mbedtls/entropy.h"
#include "mbedtls/error.h"
#include "mbedtls/ssl.h"

#include "update_http.h"

/* the Mbed TLS code of the last failure, shown on screen with the step code */
int update_tls_detail = 0;
char update_tls_sample[64] = "";

static int net_send(void *ctx, const unsigned char *buf, size_t len)
{
    const int fd = *(const int *)ctx;
    const ssize_t n = send(fd, buf, len, 0);
    return n < 0 ? UPDATE_NET_SEND_FAILED : (int)n;
}

static int net_recv(void *ctx, unsigned char *buf, size_t len)
{
    const int fd = *(const int *)ctx;
    const ssize_t n = recv(fd, buf, len, 0);
    if (n < 0) return UPDATE_NET_RECV_FAILED;
    if (n == 0) return MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY;
    return (int)n;
}

static int connect_tcp(const char *host)
{
    struct addrinfo hints, *res = NULL;
    memset(&hints, 0, sizeof hints);
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    if (getaddrinfo(host, "443", &hints, &res) != 0 || !res)
        return -1;
    const int fd = socket(res->ai_family, res->ai_socktype, res->ai_protocol);
    if (fd < 0) { freeaddrinfo(res); return -1; }
    /* a limit on waiting: when the server does not answer, the program reports it instead of freezing */
    struct timeval limit = { 10, 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &limit, sizeof limit);
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &limit, sizeof limit);
    if (connect(fd, res->ai_addr, res->ai_addrlen) != 0) { close(fd); freeaddrinfo(res); return -1; }
    freeaddrinfo(res);
    return fd;
}

/* One request to one host. Returns the status, or a negative error (see update_tls.h), or -10 to follow a redirect
 * with *next set to the new URL. */
static int one_request(const char *url, UpdateBodyFn sink, void *ctx, char *next, size_t next_cap)
{
    char host[128], path[512];
    if (http_split_url(url, host, sizeof host, path, sizeof path) != 0)
        return -1;

    const int fd = connect_tcp(host);
    if (fd < 0)
        return -2;

    mbedtls_ssl_context ssl;
    mbedtls_ssl_config conf;
    mbedtls_entropy_context ent;
    mbedtls_ctr_drbg_context drbg;
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&conf);
    mbedtls_entropy_init(&ent);
    mbedtls_ctr_drbg_init(&drbg);
    int rc = -3;
    if ((update_tls_detail = mbedtls_ctr_drbg_seed(&drbg, mbedtls_entropy_func, &ent, (const unsigned char *)"files-oussi", 11)) != 0) {
        rc = -30;                                   /* seeding the random numbers */
        goto done;
    }
    if ((update_tls_detail = mbedtls_ssl_config_defaults(&conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                                         MBEDTLS_SSL_PRESET_DEFAULT)) != 0) {
        update_tls_detail = 0;
        rc = -31;                                   /* the TLS settings */
        goto done;
    }
    mbedtls_ssl_conf_rng(&conf, mbedtls_ctr_drbg_random, &drbg);
    /* TODO: load the root certificate of github.com and use MBEDTLS_SSL_VERIFY_REQUIRED. Until then the
     * download is not checked for the server's identity; the SHA-256 in update.txt still checks the file itself. */
    mbedtls_ssl_conf_authmode(&conf, MBEDTLS_SSL_VERIFY_NONE);
    if ((update_tls_detail = mbedtls_ssl_setup(&ssl, &conf)) != 0) {
        rc = -32;                                   /* starting the connection */
        goto done;
    }
    mbedtls_ssl_set_hostname(&ssl, host);
    mbedtls_ssl_set_bio(&ssl, (void *)&fd, net_send, net_recv, NULL);
    while ((rc = mbedtls_ssl_handshake(&ssl)) != 0) {
        if (rc != MBEDTLS_ERR_SSL_WANT_READ && rc != MBEDTLS_ERR_SSL_WANT_WRITE) {
            update_tls_detail = rc;
            rc = -33;                               /* the handshake with the server */
            goto done;
        }
    }

    char req[1024];
    const int rl = snprintf(req, sizeof req,
        "GET %s HTTP/1.1\r\nHost: %s\r\nUser-Agent: FILES-oussi\r\nConnection: close\r\n\r\n", path, host);
    for (int sent = 0; sent < rl; ) {
        const int n = mbedtls_ssl_write(&ssl, (const unsigned char *)req + sent, (size_t)(rl - sent));
        if (n < 0) { rc = -3; goto done; }
        sent += n;
    }

    /* the head: everything up to the blank line. Bytes that came after it are the start of the body. */
    char head[8192];
    size_t have = 0, head_end = 0;
    int got_head = 0;
    while (!got_head) {
        if (have >= sizeof head - 1) { rc = -3; goto done; }
        const int n = mbedtls_ssl_read(&ssl, (unsigned char *)head + have, sizeof head - 1 - have);
        if (n <= 0) { rc = -2; goto done; }
        have += (size_t)n;
        head[have] = 0;
        const char *blank = strstr(head, "\r\n\r\n");
        if (blank) {
            got_head = 1;
            head_end = (size_t)(blank + 4 - head);
        }
    }
    HttpHead h;
    if (http_parse_head(head, head_end, &h) != 0) {
        /* the first bytes the server sent, printable only, so the screen can show what came back */
        size_t k = 0;
        for (; k < 60 && k < have; k++)
            update_tls_sample[k] = (head[k] >= 32 && head[k] < 127) ? head[k] : '.';
        update_tls_sample[k] = 0;
        rc = -36;
        goto done;
    }
    if (http_is_redirect(h.status)) {
        if (strncasecmp(h.location, "https://", 8) != 0) { rc = -1; goto done; }
        snprintf(next, next_cap, "%s", h.location);
        rc = -10;
        goto done;
    }
    if (h.status != 200) { rc = h.status; goto done; }
    if (h.chunked) { rc = -5; goto done; }

    /* the body: the part that came with the head first, then the rest */
    size_t total = have - head_end;
    if (total > 0 && sink(ctx, (const uint8_t *)head + head_end, total) != 0) { rc = -7; goto done; }
    unsigned char buf[4096];
    for (;;) {
        const int n = mbedtls_ssl_read(&ssl, buf, sizeof buf);
        if (n == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY || n == 0) break;
        if (n < 0) { update_tls_detail = n; rc = -35; goto done; }
        if (sink(ctx, buf, (size_t)n) != 0) { rc = -7; goto done; }
        total += (size_t)n;
    }
    if (h.content_length >= 0 && (long)total != h.content_length) { rc = -4; goto done; }
    rc = 200;

done:
    mbedtls_ssl_close_notify(&ssl);
    mbedtls_ctr_drbg_free(&drbg);
    mbedtls_entropy_free(&ent);
    mbedtls_ssl_config_free(&conf);
    mbedtls_ssl_free(&ssl);
    close(fd);
    return rc;
}

int update_https_get(const char *url, UpdateBodyFn sink, void *ctx)
{
    char cur[512], next[512];
    snprintf(cur, sizeof cur, "%s", url);
    for (int hop = 0; hop < 6; hop++) {
        const int rc = one_request(cur, sink, ctx, next, sizeof next);
        if (rc != -10)
            return rc;
        snprintf(cur, sizeof cur, "%s", next);
    }
    return -6;
}

#endif /* UPDATE_TLS */
