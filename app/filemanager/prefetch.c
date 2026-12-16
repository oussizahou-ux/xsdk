#include "prefetch.h"

#include <stdlib.h>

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
};

static void download_one(Prefetch *p, int index)
{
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

Prefetch *prefetch_open(const char **urls, int count, int ahead, const PrefetchHost *host, PrefetchFetchFn fetch)
{
    if (!urls || count <= 0 || !fetch) return NULL;
    Prefetch *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->urls = urls;
    p->count = count;
    p->ahead = ahead < 1 ? 1 : (ahead > SLOTS ? SLOTS : ahead);
    p->fetch = fetch;
    if (host) p->host = *host;
    p->threaded = p->host.start != NULL && p->host.sleep_ms != NULL;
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
    Slot *s = &p->slots[i % SLOTS];
    int result;
    if (s->state == 1) {
        *data = s->data;
        *len = s->len;
        s->data = NULL;
        result = 1;
    } else {
        result = s->code ? s->code : -1;
    }
    s->state = 0;
    __atomic_store_n(&p->consumed, i + 1, __ATOMIC_RELEASE);
    return result;
}

void prefetch_close(Prefetch *p)
{
    if (!p) return;
    __atomic_store_n(&p->stop, 1, __ATOMIC_RELEASE);
    if (p->threaded) while (!__atomic_load_n(&p->finished, __ATOMIC_ACQUIRE)) p->host.sleep_ms(2);
    for (int i = 0; i < SLOTS; i++) free(p->slots[i].data);
    free(p);
}
