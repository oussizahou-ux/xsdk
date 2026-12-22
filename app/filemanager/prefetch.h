/* prefetch: downloads the segments of a stream on a second thread, a few ahead of the decoder. The thread comes
 * from the host (start / sleep). Without a thread, each segment is downloaded when it is asked for. */
#ifndef PREFETCH_H
#define PREFETCH_H
#include <stddef.h>
#include <stdint.h>

typedef struct {
    void (*start)(void (*fn)(void *), void *ctx);   /* runs fn(ctx) on another thread; NULL = no thread */
    void (*sleep_ms)(int ms);
    int (*cancelled)(void);                          /* polled while waiting; non-zero = stop (may be NULL) */
} PrefetchHost;

/* downloads one address: returns the HTTP status (200 = ok) or a negative error; *data is malloc'ed */
typedef int (*PrefetchFetchFn)(const char *url, uint8_t **data, size_t *len);

typedef struct Prefetch Prefetch;

Prefetch *prefetch_open(const char **urls, int count, int ahead, const PrefetchHost *host, PrefetchFetchFn fetch);
/* next segment in order: 1 with bytes (caller frees), 0 when done, or a negative error code */
int prefetch_next(Prefetch *p, uint8_t **data, size_t *len);
void prefetch_close(Prefetch *p);

/* Same, but each downloaded segment is kept on disk in `dir` (files b000000.seg, ...) instead of memory, so a
 * longer part of the stream can be kept ahead. `ahead` counts segments. The files are removed as they are read,
 * and the rest is removed on close. Returns NULL when the folder is not usable. */
Prefetch *prefetch_open_disk(const char **urls, int count, int ahead, const PrefetchHost *host,
                             PrefetchFetchFn fetch, const char *dir);

#endif
