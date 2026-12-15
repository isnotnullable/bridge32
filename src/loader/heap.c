/*
 * The guest heap: memory for malloc, HeapAlloc and host code that hands
 * data to the guest. Blocks live in guest memory, but all bookkeeping is
 * kept on the host, so a guest that overruns a block can corrupt its
 * neighbours (as on Windows) but never the allocator.
 *
 * Small and medium requests (up to 512 KiB) are rounded up to a size class
 * and carved from 4 MiB arenas; freed blocks go on their class's free list
 * and are reused first. Larger requests get pages of their own, which are
 * unmapped when freed. Blocks are 16-byte aligned.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "process.h"

#include <stdlib.h>

#define ARENA_SIZE   (4u << 20)
#define ARENA_HINT   0x20000000u
#define SMALL_STEP   16u
#define SMALL_MAX    512u
#define MEDIUM_MAX   (512u << 10)
#define NUM_CLASSES  (SMALL_MAX / SMALL_STEP + 40)
#define CLASS_DIRECT 0xFFFFu

enum { SLOT_EMPTY = 0, SLOT_GONE = 1 };   /* real addresses are 16-aligned */

typedef struct hent {
    uint32_t addr;
    uint32_t size;     /* bytes requested */
    uint16_t cls;      /* size class, or CLASS_DIRECT */
    uint16_t heap;     /* owning heap id (0 is the process heap) */
} hent;

typedef struct { uint32_t *a; uint32_t n, cap; } stack32;

struct b32_heap {
    hent    *tab;
    uint32_t cap, used, gone;
    stack32  freel[NUM_CLASSES];
    uint32_t arena_cur, arena_end;
    uint64_t in_use;
};

/* ---- size classes ---------------------------------------------------------- */

static unsigned class_of(uint32_t size)
{
    unsigned j = 0;
    uint32_t base = SMALL_MAX;
    if (size <= SMALL_MAX) return size ? (size - 1) / SMALL_STEP : 0;
    /* four classes per power of two above 512: 640, 768, 896, 1024, 1280, ... */
    while (size > base * 2) { base *= 2; j++; }
    return SMALL_MAX / SMALL_STEP + j * 4 + (unsigned)((size - base - 1) / (base / 4));
}

static uint32_t class_size(unsigned k)
{
    unsigned j;
    if (k < SMALL_MAX / SMALL_STEP) return (k + 1) * SMALL_STEP;
    k -= SMALL_MAX / SMALL_STEP;
    j = k / 4;
    return (SMALL_MAX << j) + (k % 4 + 1) * ((SMALL_MAX << j) / 4);
}

/* ---- the address table (open addressing, linear probing) ------------------- */

static uint32_t hash32(uint32_t a)
{
    a = (a >> 4) * 0x9E3779B1u;
    return a ^ (a >> 15);
}

static hent *lookup(struct b32_heap *h, uint32_t addr)
{
    uint32_t i;
    if (!h->cap || (addr & 15) || !addr) return NULL;
    for (i = hash32(addr) & (h->cap - 1);; i = (i + 1) & (h->cap - 1)) {
        if (h->tab[i].addr == addr) return &h->tab[i];
        if (h->tab[i].addr == SLOT_EMPTY) return NULL;
    }
}

static int grow_table(struct b32_heap *h)
{
    uint32_t ncap = h->cap ? h->cap * 2 : 1024, i;
    hent *n, *old = h->tab;
    if (h->cap && (h->used - h->gone) * 4 < h->cap) ncap = h->cap;   /* just drop tombstones */
    n = (hent *)calloc(ncap, sizeof *n);
    if (!n) return 0;
    for (i = 0; i < h->cap; i++) {
        uint32_t a = old[i].addr, j;
        if (a == SLOT_EMPTY || a == SLOT_GONE) continue;
        for (j = hash32(a) & (ncap - 1); n[j].addr; j = (j + 1) & (ncap - 1)) {}
        n[j] = old[i];
    }
    free(old);
    h->tab = n;
    h->used -= h->gone;
    h->gone = 0;
    h->cap = ncap;
    return 1;
}

static int insert(struct b32_heap *h, const hent *e)
{
    uint32_t i;
    if ((h->used + 1) * 4 > h->cap * 3 && !grow_table(h)) return 0;
    for (i = hash32(e->addr) & (h->cap - 1); h->tab[i].addr > SLOT_GONE; i = (i + 1) & (h->cap - 1)) {}
    if (h->tab[i].addr == SLOT_GONE) h->gone--;
    else h->used++;
    h->tab[i] = *e;
    return 1;
}

static int push32(stack32 *s, uint32_t v)
{
    if (s->n == s->cap) {
        uint32_t cap = s->cap ? s->cap * 2 : 64;
        uint32_t *n = (uint32_t *)realloc(s->a, cap * sizeof *n);
        if (!n) return 0;
        s->a = n;
        s->cap = cap;
    }
    s->a[s->n++] = v;
    return 1;
}

/* ---- allocation ------------------------------------------------------------ */

static struct b32_heap *heap_of(b32_process *p)
{
    if (!p->heap) p->heap = (struct b32_heap *)calloc(1, sizeof *p->heap);
    return p->heap;
}

void b32_heap_destroy(b32_process *p)
{
    unsigned k;
    if (!p->heap) return;
    for (k = 0; k < NUM_CLASSES; k++) free(p->heap->freel[k].a);
    free(p->heap->tab);
    free(p->heap);
    p->heap = NULL;
}

static uint32_t carve(b32_process *p, struct b32_heap *h, uint32_t bytes)
{
    uint32_t a;
    if (h->arena_end - h->arena_cur < bytes) {
        uint32_t base = b32_mem_find_free(p->mem, ARENA_HINT, ARENA_SIZE);
        if (!base || b32_mem_map(p->mem, base, ARENA_SIZE, B32_PROT_RW) != B32_OK) return 0;
        h->arena_cur = base;
        h->arena_end = base + ARENA_SIZE;
    }
    a = h->arena_cur;
    h->arena_cur += bytes;
    return a;
}

uint32_t b32_heap_alloc(b32_process *p, uint32_t size, unsigned heap_id, int zero)
{
    struct b32_heap *h = heap_of(p);
    hent e;
    uint32_t a, bytes;
    int fresh = 0;
    if (!h) return 0;
    if (size > 0xF0000000u) return 0;
    if (size > MEDIUM_MAX) {
        bytes = (size + B32_PAGE_SIZE - 1) & ~(B32_PAGE_SIZE - 1);
        a = b32_mem_find_free(p->mem, ARENA_HINT, bytes);
        if (!a || b32_mem_map(p->mem, a, bytes, B32_PROT_RW) != B32_OK) return 0;
        e.cls = CLASS_DIRECT;
        fresh = 1;
    } else {
        unsigned k = class_of(size);
        stack32 *s = &h->freel[k];
        bytes = class_size(k);
        if (s->n) a = s->a[--s->n];
        else {
            a = carve(p, h, bytes);
            if (!a) return 0;
            fresh = 1;
        }
        e.cls = (uint16_t)k;
    }
    e.addr = a;
    e.size = size;
    e.heap = (uint16_t)heap_id;
    if (!insert(h, &e)) return 0;
    h->in_use += size;
    if (zero && !fresh) {
        void *hp = b32_mem_host_ptr(p->mem, a, size ? size : 1);
        if (hp) memset(hp, 0, size);
    }
    return a;
}

static void release(b32_process *p, struct b32_heap *h, hent *e)
{
    h->in_use -= e->size;
    if (e->cls == CLASS_DIRECT) {
        b32_mem_unmap(p->mem, e->addr, (e->size + B32_PAGE_SIZE - 1) & ~(B32_PAGE_SIZE - 1));
    } else if (!push32(&h->freel[e->cls], e->addr)) {
        /* out of host memory for the free list: leak the block */
    }
    e->addr = SLOT_GONE;
    h->gone++;
}

int b32_heap_free(b32_process *p, uint32_t addr)
{
    struct b32_heap *h = p->heap;
    hent *e;
    if (!addr) return 1;
    e = h ? lookup(h, addr) : NULL;
    if (!e) {
        b32_proc_log(p, B32_LOG_WARN, "free of %08x, which is not a heap block", (unsigned)addr);
        return 0;
    }
    release(p, h, e);
    return 1;
}

long long b32_heap_size(b32_process *p, uint32_t addr)
{
    hent *e = p->heap ? lookup(p->heap, addr) : NULL;
    return e ? (long long)e->size : -1;
}

uint32_t b32_heap_realloc(b32_process *p, uint32_t addr, uint32_t size, unsigned heap_id, int zero)
{
    struct b32_heap *h = p->heap;
    hent *e;
    uint32_t n, old;
    if (!addr) return b32_heap_alloc(p, size, heap_id, zero);
    e = h ? lookup(h, addr) : NULL;
    if (!e) {
        b32_proc_log(p, B32_LOG_WARN, "realloc of %08x, which is not a heap block", (unsigned)addr);
        return 0;
    }
    old = e->size;
    if (e->cls != CLASS_DIRECT && size <= class_size(e->cls) && size > class_size(e->cls) / 2) {
        /* fits in place */
        if (zero && size > old) {
            void *hp = b32_mem_host_ptr(p->mem, addr + old, size - old);
            if (hp) memset(hp, 0, size - old);
        }
        h->in_use += (uint64_t)size - old;
        e->size = size;
        return addr;
    }
    n = b32_heap_alloc(p, size, e->heap, zero);
    if (!n) return 0;
    e = lookup(h, addr);      /* the table may have moved */
    {
        uint32_t c = old < size ? old : size;
        void *src = b32_mem_host_ptr(p->mem, addr, c ? c : 1), *dst = b32_mem_host_ptr(p->mem, n, c ? c : 1);
        if (src && dst && c) memmove(dst, src, c);
    }
    release(p, h, e);
    return n;
}

void b32_heap_free_all(b32_process *p, unsigned heap_id)
{
    struct b32_heap *h = p->heap;
    uint32_t i;
    if (!h) return;
    for (i = 0; i < h->cap; i++)
        if (h->tab[i].addr > SLOT_GONE && h->tab[i].heap == heap_id) release(p, h, &h->tab[i]);
}

/* ---- public API -------------------------------------------------------------- */

/* Each takes the calling thread's turn in a multithreaded process (thread.c). */
uint32_t b32_process_malloc(b32_process *p, uint32_t size)
{
    uint32_t a;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, size, 0, 0);
    b32_proc_leave(p);
    return a;
}
uint32_t b32_process_calloc(b32_process *p, uint32_t size)
{
    uint32_t a;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, size, 0, 1);
    b32_proc_leave(p);
    return a;
}
void b32_process_free(b32_process *p, uint32_t addr)
{
    b32_proc_enter(p);
    b32_heap_free(p, addr);
    b32_proc_leave(p);
}
uint32_t b32_process_realloc(b32_process *p, uint32_t addr, uint32_t size)
{
    uint32_t a;
    b32_proc_enter(p);
    a = b32_heap_realloc(p, addr, size, 0, 0);
    b32_proc_leave(p);
    return a;
}

uint32_t b32_process_strdup(b32_process *p, const char *s)
{
    size_t n = strlen(s) + 1;
    uint32_t a;
    if (n > 0x7FFFFFFFu) return 0;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, (uint32_t)n, 0, 0);
    if (a && b32_mem_write(p->mem, a, s, n) != B32_OK) { b32_heap_free(p, a); a = 0; }
    b32_proc_leave(p);
    return a;
}

const char *b32_process_str(b32_process *p, uint32_t addr)
{
    /* walk page by page until the terminator, checking each page is mapped */
    uint32_t a = addr;
    if (!addr) return NULL;
    for (;;) {
        uint32_t page_end = (a | (B32_PAGE_SIZE - 1)) + 1, n = page_end - a;
        const char *hp = (const char *)b32_mem_host_ptr(p->mem, a, n);
        if (!hp || b32_mem_query(p->mem, a) < 0) return NULL;
        if (memchr(hp, 0, n)) return (const char *)b32_mem_host_ptr(p->mem, addr, 1);
        if (page_end == 0) return NULL;
        a = page_end;
    }
}
