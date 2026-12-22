#include "prefetch.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SLOTS 16

typedef struct {
    uint8_t *data;
    size_t len;
    int state;               /* 0 empty, 1 ready, 2 failed */
    int code;
} Slot;

struct Prefetch {
    const char **urls;
    int count, ahead;
    PrefetchHost host;
    PrefetchFetchFn fetch;
    Slot slots[SLOTS];
    volatile int produced;   /* segments downloaded or failed so far */
    volatile int consumed;   /* segments handed to the decoder so far */
    volatile int stop;
    volatile int finished;   /* the download thread has left */
    int threaded;
    const char *dir;         /* disk mode: each segment is kept as a file in dir */
    int *status;             /* disk mode: 200 = file written, otherwise the error */
};

static void disk_path(const Prefetch *p, int index, char *out, size_t cap)
{
    snprintf(out, cap, "%s/b%06d.seg", p->dir, index);
}

static void download_disk(Prefetch *p, int index)
{
    uint8_t *data = NULL;
    size_t len = 0;
    const int rc = p->fetch(p->urls[index], &data, &len);
    int st = rc;
    if (rc == 200) {
        char path[512];
        disk_path(p, index, path, sizeof path);
        FILE *f = fopen(path, "wb");
        if (!f || fwrite(data, 1, len, f) != len) st = -4;
        if (f) fclose(f);
        if (st != 200) remove(path);
    }
    free(data);
    p->status[index] = st;
    __atomic_store_n(&p->produced, index + 1, __ATOMIC_RELEASE);
}

static void download_one(Prefetch *p, int index)
{
    if (p->dir) { download_disk(p, index); return; }
    Slot *s = &p->slots[index % SLOTS];
    uint8_t *data = NULL;
    size_t len = 0;
    const int rc = p->fetch(p->urls[index], &data, &len);
    if (rc == 200) { s->data = data; s->len = len; s->state = 1; }
    else { free(data); s->state = 2; s->code = rc; }
    __atomic_store_n(&p->produced, index + 1, __ATOMIC_RELEASE);
}

static void worker(void *ctx)
{
    Prefetch *p = ctx;
    for (int i = 0; i < p->count && !p->stop; i++) {
        while (i - __atomic_load_n(&p->consumed, __ATOMIC_ACQUIRE) >= p->ahead && !p->stop) p->host.sleep_ms(5);
        if (p->stop) break;
        download_one(p, i);
    }
    __atomic_store_n(&p->finished, 1, __ATOMIC_RELEASE);
}

static Prefetch *open_common(const char **urls, int count, int ahead, const PrefetchHost *host, PrefetchFetchFn fetch)
{
    Prefetch *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->urls = urls;
    p->count = count;
    p->ahead = ahead;
    p->fetch = fetch;
    if (host) p->host = *host;
    p->threaded = p->host.start != NULL && p->host.sleep_ms != NULL;
    return p;
}

Prefetch *prefetch_open(const char **urls, int count, int ahead, const PrefetchHost *host, PrefetchFetchFn fetch)
{
    if (!urls || count <= 0 || !fetch) return NULL;
    Prefetch *p = open_common(urls, count, ahead < 1 ? 1 : (ahead > SLOTS ? SLOTS : ahead), host, fetch);
    if (!p) return NULL;
    if (p->threaded) p->host.start(worker, p);
    return p;
}

Prefetch *prefetch_open_disk(const char **urls, int count, int ahead, const PrefetchHost *host,
                             PrefetchFetchFn fetch, const char *dir)
{
    if (!urls || count <= 0 || !fetch || !dir) return NULL;
    Prefetch *p = open_common(urls, count, ahead < 1 ? 1 : ahead, host, fetch);
    if (!p) return NULL;
    p->dir = dir;
    p->status = calloc((size_t)count, sizeof *p->status);
    if (!p->status) { free(p); return NULL; }
    if (p->threaded) p->host.start(worker, p);
    return p;
}

int prefetch_next(Prefetch *p, uint8_t **data, size_t *len)
{
    if (!p) return -1;
    const int i = p->consumed;
    if (i >= p->count) return 0;
    if (p->threaded) {
        while (__atomic_load_n(&p->produced, __ATOMIC_ACQUIRE) <= i) {
            if (p->host.cancelled && p->host.cancelled()) return -20;   /* the user stopped it */
            p->host.sleep_ms(2);
        }
    } else {
        download_one(p, i);
    }
    int result;
    if (p->dir) {
        char path[512];
        disk_path(p, i, path, sizeof path);
        if (p->status[i] == 200) {
            FILE *f = fopen(path, "rb");
            long n = 0;
            if (f && fseek(f, 0, SEEK_END) == 0) n = ftell(f);
            if (f) rewind(f);
            uint8_t *buf = n > 0 ? malloc((size_t)n) : NULL;
            if (buf && f && fread(buf, 1, (size_t)n, f) == (size_t)n) {
                *data = buf;
                *len = (size_t)n;
                result = 1;
            } else {
                free(buf);
                result = -4;
            }
            if (f) fclose(f);
        } else {
            result = p->status[i] ? p->status[i] : -1;
        }
        remove(path);
    } else {
        Slot *s = &p->slots[i % SLOTS];
        if (s->state == 1) {
            *data = s->data;
            *len = s->len;
            s->data = NULL;
            result = 1;
        } else {
            result = s->code ? s->code : -1;
        }
        s->state = 0;
    }
    __atomic_store_n(&p->consumed, i + 1, __ATOMIC_RELEASE);
    return result;
}

void prefetch_close(Prefetch *p)
{
    if (!p) return;
    __atomic_store_n(&p->stop, 1, __ATOMIC_RELEASE);
    if (p->threaded) while (!__atomic_load_n(&p->finished, __ATOMIC_ACQUIRE)) p->host.sleep_ms(2);
    if (p->dir) {
        /* the files that were downloaded but not played are removed */
        const int done = __atomic_load_n(&p->produced, __ATOMIC_ACQUIRE);
        for (int i = p->consumed; i < done; i++) {
            if (p->status[i] == 200) {
                char path[512];
                disk_path(p, i, path, sizeof path);
                remove(path);
            }
        }
        free(p->status);
    } else {
        for (int i = 0; i < SLOTS; i++) free(p->slots[i].data);
    }
    free(p);
}
