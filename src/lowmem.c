/* Allocator for guest-visible memory, which must live below 4 GiB. */
#define _GNU_SOURCE
#include "loader.h"
#include <pthread.h>
#include <stdio.h>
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
#define LOW_BASE 0x20000000u
static uintptr_t hint = LOW_BASE, low_limit = 0xf0000000u;
static pthread_mutex_t gap_lock = PTHREAD_MUTEX_INITIALIZER;
static uint64_t mapped_now, heap_live;                      /* for the memory log */

/* -addrspace: keep everything for the game below this address, as a 32-bit Windows would below 2 GiB */
void low_set_limit(uint32_t limit) { if (limit > LOW_BASE + (64u << 20) && limit <= 0xf0000000u) low_limit = limit; }
uint32_t low_get_limit(void) { return (uint32_t)low_limit; }
void low_stats(uint64_t *mapped, uint64_t *live) { *mapped = __atomic_load_n(&mapped_now, __ATOMIC_RELAXED); *live = __atomic_load_n(&heap_live, __ATOMIC_RELAXED); }

/* First hole of at least this size between LOW_BASE and the limit, from the kernel's list of what is mapped. */
static uintptr_t find_gap(size_t size)
{
    FILE *f = fopen("/proc/self/maps", "r");
    if (!f) return 0;
    char line[512]; uintptr_t prev = LOW_BASE, found = 0;
    while (fgets(line, sizeof line, f)) {
        unsigned long long a, b;
        if (sscanf(line, "%llx-%llx", &a, &b) != 2) continue;
        if (a >= low_limit) break;
        if (a > prev && a - prev >= size + 0x20000) { found = (prev + 0xffff) & ~(uintptr_t)0xffff; break; }
        if (b > prev) prev = b;
    }
    fclose(f);
    if (!found && prev < low_limit && low_limit - prev >= size + 0x20000) found = (prev + 0xffff) & ~(uintptr_t)0xffff;
    return found;
}

void *low_map(size_t size, uint32_t fixed)
{
    size = (size + 4095) & ~(size_t)4095;
    if (fixed) {
        void *p = mmap(P(fixed), size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        return p == P(fixed) ? p : (p != MAP_FAILED ? (munmap(p, size), NULL) : NULL);
    }
    /* Fast path: the next address never handed out. Once that runs into something or reaches the limit,
     * look for a hole that was freed again: without this the address space ran out for good after a few
     * GiB of large allocations had come and gone, however little was in use. */
    for (int tries = 0; tries < 8; tries++) {
        uintptr_t at = __atomic_fetch_add(&hint, (size + 0xffff) & ~(uintptr_t)0xffff, __ATOMIC_RELAXED);
        if (at + size > low_limit) break;
        void *p = mmap((void *)at, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)at) { __atomic_fetch_add(&mapped_now, size, __ATOMIC_RELAXED); return p; }
        if (p != MAP_FAILED) munmap(p, size);
    }
    pthread_mutex_lock(&gap_lock);
    void *got = NULL;
    for (int tries = 0; tries < 16 && !got; tries++) {
        uintptr_t at = find_gap(size);
        if (!at) break;
        void *p = mmap((void *)at, size, PROT_READ | PROT_WRITE | PROT_EXEC,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (p == (void *)at) got = p; else if (p != MAP_FAILED) munmap(p, size);
    }
    if (got) {
        __atomic_fetch_add(&mapped_now, size, __ATOMIC_RELAXED);
        __atomic_store_n(&hint, ((uintptr_t)got + size + 0xffff) & ~(uintptr_t)0xffff, __ATOMIC_RELAXED);   /* go on from inside this hole */
    }
    pthread_mutex_unlock(&gap_lock);
    return got;
}

void low_unmap(void *p, size_t size) { size = (size + 4095) & ~(size_t)4095; munmap(p, size); __atomic_fetch_sub(&mapped_now, size, __ATOMIC_RELAXED); }

void *lalloc(size_t size, int zero)
{
    size_t need = size + HDR;
    struct hdr *h;
    if (need > (1u << MAXSHIFT)) {
        h = low_map(need, 0);
        if (!h) return NULL;
        h->cls = 0; h->size = size;
        __atomic_fetch_add(&heap_live, size, __ATOMIC_RELAXED);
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
    __atomic_fetch_add(&heap_live, 1u << c, __ATOMIC_RELAXED);
    if (zero) memset((char *)h + HDR, 0, size);
    return (char *)h + HDR;
}

size_t lsize(void *p) { return ((struct hdr *)((char *)p - HDR))->size; }

void lfree(void *p)
{
    if (!p) return;
    struct hdr *h = (struct hdr *)((char *)p - HDR);
    if (!h->cls) { __atomic_fetch_sub(&heap_live, h->size, __ATOMIC_RELAXED); low_unmap(h, h->size + HDR); return; }
    int c = h->cls;
    __atomic_fetch_sub(&heap_live, 1u << c, __ATOMIC_RELAXED);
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
