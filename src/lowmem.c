/* Allocator for guest-visible memory, which must live below 4 GiB. */
#define _GNU_SOURCE
#include "loader.h"
#include <pthread.h>
#include <string.h>
#include <sys/mman.h>

#define HDR 16
#define MINSHIFT 5
#define MAXSHIFT 20                 /* classes up to 1 MiB; larger is mmap'd */
#define ARENA (8u << 20)

struct hdr { uint32_t cls; uint32_t pad; uint64_t size; };   /* size = usable bytes */
struct freeblk { struct freeblk *next; };

static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
static struct freeblk *freelist[MAXSHIFT + 1];
static char *arena_cur, *arena_end;
static uintptr_t hint = 0x20000000;

void *low_map(size_t size, uint32_t fixed)
{
    size = (size + 4095) & ~(size_t)4095;
    if (fixed) {
        void *p = mmap(P(fixed), size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        return p == P(fixed) ? p : (p != MAP_FAILED ? (munmap(p, size), NULL) : NULL);
    }
    for (int tries = 0; tries < 4096; tries++) {
        uintptr_t at = __atomic_fetch_add(&hint, (size + 0xffff) & ~(uintptr_t)0xffff, __ATOMIC_RELAXED);
        if (at + size > 0xf0000000u) break;
        void *p = mmap((void *)at, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)at) return p;
        if (p != MAP_FAILED) munmap(p, size);
    }
    return NULL;
}

void low_unmap(void *p, size_t size) { munmap(p, (size + 4095) & ~(size_t)4095); }

void *lalloc(size_t size, int zero)
{
    size_t need = size + HDR;
    struct hdr *h;
    if (need > (1u << MAXSHIFT)) {
        h = low_map(need, 0);
        if (!h) return NULL;
        h->cls = 0; h->size = size;
        return (char *)h + HDR;                     /* fresh pages are zero */
    }
    int c = MINSHIFT;
    while ((1u << c) < need) c++;
    pthread_mutex_lock(&lock);
    if (freelist[c]) {
        h = (struct hdr *)freelist[c];
        freelist[c] = freelist[c]->next;
    } else {
        if (!arena_cur || arena_cur + (1u << c) > arena_end) {
            arena_cur = low_map(ARENA, 0);
            if (!arena_cur) { pthread_mutex_unlock(&lock); return NULL; }
            arena_end = arena_cur + ARENA;
        }
        h = (struct hdr *)arena_cur;
        arena_cur += 1u << c;
    }
    pthread_mutex_unlock(&lock);
    h->cls = c; h->size = size;
    if (zero) memset((char *)h + HDR, 0, size);
    return (char *)h + HDR;
}

size_t lsize(void *p) { return ((struct hdr *)((char *)p - HDR))->size; }

void lfree(void *p)
{
    if (!p) return;
    struct hdr *h = (struct hdr *)((char *)p - HDR);
    if (!h->cls) { low_unmap(h, h->size + HDR); return; }
    int c = h->cls;
    pthread_mutex_lock(&lock);
    ((struct freeblk *)h)->next = freelist[c];
    freelist[c] = (struct freeblk *)h;
    pthread_mutex_unlock(&lock);
}

void *lrealloc(void *p, size_t size, int zero)
{
    if (!p) return lalloc(size, zero);
    struct hdr *h = (struct hdr *)((char *)p - HDR);
    size_t old = h->size;
    size_t cap = h->cls ? (1u << h->cls) - HDR : ((old + HDR + 4095) & ~(size_t)4095) - HDR;
    if (size <= cap) {
        if (zero && size > old) memset((char *)p + old, 0, size - old);
        h->size = size;
        return p;
    }
    void *n = lalloc(size, 0);
    if (!n) return NULL;
    memcpy(n, p, old);
    if (zero) memset((char *)n + old, 0, size - old);
    lfree(p);
    return n;
}

char *lstrdup(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = lalloc(n, 0);
    memcpy(d, s, n);
    return d;
}
