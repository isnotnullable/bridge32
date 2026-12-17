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
    u32 addr;
    u32 size;          /* bytes requested */
    u16 cls;           /* size class, or CLASS_DIRECT */
    u16 heap;          /* owning heap id (0 is the process heap) */
} hent;

typedef struct { u32 *a; u32 n, cap; } stack32;

struct b32_heap {
    hent    *tab;
    u32 cap, used, gone;
    stack32  freel[NUM_CLASSES];
    u32 arena_cur, arena_end;
    u64 in_use;
};

/* ---- size classes ---------------------------------------------------------- */

static u32 class_of(u32 size)
{
    u32 j = 0;
    u32 base = SMALL_MAX;
    if (size <= SMALL_MAX) return size ? (size - 1) / SMALL_STEP : 0;
    /* four classes per power of two above 512: 640, 768, 896, 1024, 1280, ... */
    while (size > base * 2) { base *= 2; j++; }
    return SMALL_MAX / SMALL_STEP + j * 4 + (u32)((size - base - 1) / (base / 4));
}

static u32 class_size(u32 k)
{
    u32 j;
    if (k < SMALL_MAX / SMALL_STEP) return (k + 1) * SMALL_STEP;
    k -= SMALL_MAX / SMALL_STEP;
    j = k / 4;
    return (SMALL_MAX << j) + (k % 4 + 1) * ((SMALL_MAX << j) / 4);
}

/* ---- the address table (open addressing, linear probing) ------------------- */

static u32 hash32(u32 a)
{
    a = (a >> 4) * 0x9E3779B1u;
    return a ^ (a >> 15);
}

static hent *lookup(struct b32_heap *h, u32 addr)
{
    u32 i;
    if (!h->cap || (addr & 15) || !addr) return NULL;
    for (i = hash32(addr) & (h->cap - 1);; i = (i + 1) & (h->cap - 1)) {
        if (h->tab[i].addr == addr) return &h->tab[i];
        if (h->tab[i].addr == SLOT_EMPTY) return NULL;
    }
}

static int grow_table(struct b32_heap *h)
{
    u32 ncap = h->cap ? h->cap * 2 : 1024, i;
    hent *n, *old = h->tab;
    if (h->cap && (h->used - h->gone) * 4 < h->cap) ncap = h->cap;   /* just drop tombstones */
    n = (hent *)calloc(ncap, sizeof *n);
    if (!n) return 0;
    for (i = 0; i < h->cap; i++) {
        u32 a = old[i].addr, j;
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
    u32 i;
    if ((h->used + 1) * 4 > h->cap * 3 && !grow_table(h)) return 0;
    for (i = hash32(e->addr) & (h->cap - 1); h->tab[i].addr > SLOT_GONE; i = (i + 1) & (h->cap - 1)) {}
    if (h->tab[i].addr == SLOT_GONE) h->gone--;
    else h->used++;
    h->tab[i] = *e;
    return 1;
}

static int push32(stack32 *s, u32 v)
{
    if (s->n == s->cap) {
        u32 cap = s->cap ? s->cap * 2 : 64;
        u32 *n = (u32 *)realloc(s->a, cap * sizeof *n);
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
    u32 k;
    if (!p->heap) return;
    for (k = 0; k < NUM_CLASSES; k++) free(p->heap->freel[k].a);
    free(p->heap->tab);
    free(p->heap);
    p->heap = NULL;
}

static u32 carve(b32_process *p, struct b32_heap *h, u32 bytes)
{
    u32 a;
    if (h->arena_end - h->arena_cur < bytes) {
        u32 base = b32_mem_find_free(p->mem, ARENA_HINT, ARENA_SIZE);
        if (!base || b32_mem_map(p->mem, base, ARENA_SIZE, B32_PROT_RW) != B32_OK) return 0;
        h->arena_cur = base;
        h->arena_end = base + ARENA_SIZE;
    }
    a = h->arena_cur;
    h->arena_cur += bytes;
    return a;
}

u32 b32_heap_alloc(b32_process *p, u32 size, u32 heap_id, int zero)
{
    struct b32_heap *h = heap_of(p);
    hent e;
    u32 a, bytes;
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
        u32 k = class_of(size);
        stack32 *s = &h->freel[k];
        bytes = class_size(k);
        if (s->n) a = s->a[--s->n];
        else {
            a = carve(p, h, bytes);
            if (!a) return 0;
            fresh = 1;
        }
        e.cls = (u16)k;
    }
    e.addr = a;
    e.size = size;
    e.heap = (u16)heap_id;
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

int b32_heap_free(b32_process *p, u32 addr)
{
    struct b32_heap *h = p->heap;
    hent *e;
    if (!addr) return 1;
    e = h ? lookup(h, addr) : NULL;
    if (!e) {
        b32_proc_log(p, B32_LOG_WARN, "free of %08x, which is not a heap block", (u32)addr);
        return 0;
    }
    release(p, h, e);
    return 1;
}

s64 b32_heap_size(b32_process *p, u32 addr)
{
    hent *e = p->heap ? lookup(p->heap, addr) : NULL;
    return e ? (s64)e->size : -1;
}

u32 b32_heap_realloc(b32_process *p, u32 addr, u32 size, u32 heap_id, int zero)
{
    struct b32_heap *h = p->heap;
    hent *e;
    u32 n, old;
    if (!addr) return b32_heap_alloc(p, size, heap_id, zero);
    e = h ? lookup(h, addr) : NULL;
    if (!e) {
        b32_proc_log(p, B32_LOG_WARN, "realloc of %08x, which is not a heap block", (u32)addr);
        return 0;
    }
    old = e->size;
    if (e->cls != CLASS_DIRECT && size <= class_size(e->cls) && size > class_size(e->cls) / 2) {
        /* fits in place */
        if (zero && size > old) {
            void *hp = b32_mem_host_ptr(p->mem, addr + old, size - old);
            if (hp) memset(hp, 0, size - old);
        }
        h->in_use += (u64)size - old;
        e->size = size;
        return addr;
    }
    n = b32_heap_alloc(p, size, e->heap, zero);
    if (!n) return 0;
    e = lookup(h, addr);      /* the table may have moved */
    {
        u32 c = old < size ? old : size;
        void *src = b32_mem_host_ptr(p->mem, addr, c ? c : 1), *dst = b32_mem_host_ptr(p->mem, n, c ? c : 1);
        if (src && dst && c) memmove(dst, src, c);
    }
    release(p, h, e);
    return n;
}

void b32_heap_free_all(b32_process *p, u32 heap_id)
{
    struct b32_heap *h = p->heap;
    u32 i;
    if (!h) return;
    for (i = 0; i < h->cap; i++)
        if (h->tab[i].addr > SLOT_GONE && h->tab[i].heap == heap_id) release(p, h, &h->tab[i]);
}

/* ---- public API -------------------------------------------------------------- */

/* Each takes the calling thread's turn in a multithreaded process (thread.c). */
u32 b32_process_malloc(b32_process *p, u32 size)
{
    u32 a;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, size, 0, 0);
    b32_proc_leave(p);
    return a;
}
u32 b32_process_calloc(b32_process *p, u32 size)
{
    u32 a;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, size, 0, 1);
    b32_proc_leave(p);
    return a;
}
void b32_process_free(b32_process *p, u32 addr)
{
    b32_proc_enter(p);
    b32_heap_free(p, addr);
    b32_proc_leave(p);
}
u32 b32_process_realloc(b32_process *p, u32 addr, u32 size)
{
    u32 a;
    b32_proc_enter(p);
    a = b32_heap_realloc(p, addr, size, 0, 0);
    b32_proc_leave(p);
    return a;
}

u32 b32_process_strdup(b32_process *p, const char *s)
{
    size_t n = strlen(s) + 1;
    u32 a;
    if (n > 0x7FFFFFFFu) return 0;
    b32_proc_enter(p);
    a = b32_heap_alloc(p, (u32)n, 0, 0);
    if (a && b32_mem_write(p->mem, a, s, n) != B32_OK) { b32_heap_free(p, a); a = 0; }
    b32_proc_leave(p);
    return a;
}

const char *b32_process_str(b32_process *p, u32 addr)
{
    /* walk page by page until the terminator, checking each page is mapped */
    u32 a = addr;
    if (!addr) return NULL;
    for (;;) {
        u32 page_end = (a | (B32_PAGE_SIZE - 1)) + 1, n = page_end - a;
        const char *hp = (const char *)b32_mem_host_ptr(p->mem, a, n);
        if (!hp || b32_mem_query(p->mem, a) < 0) return NULL;
        if (memchr(hp, 0, n)) return (const char *)b32_mem_host_ptr(p->mem, addr, 1);
        if (page_end == 0) return NULL;
        a = page_end;
    }
}
