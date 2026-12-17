/*
 * CPU state, translation cache and the run loop.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Guest code is decoded once into blocks of b32_insn records (a "cached
 * threaded interpreter"). A block ends at a control transfer, at
 * B32_BLOCK_MAX instructions, or before an instruction that could not be
 * fetched. The run loop looks blocks up by eip, chains straight to the
 * previous block's successor when it can, and calls each record's handler.
 */
#include "ops.h"
#include "jit.h"

#include <stdlib.h>

#define B32_BLOCK_MAX   64
#define B32_HASH_BITS   14
#define B32_HASH_SIZE   (1u << B32_HASH_BITS)
#define B32_ARENA_SIZE  (8u << 20)

typedef struct b32_cache {
    b32_block *hash[B32_HASH_SIZE];
    uint8_t   *arena;
    size_t     used;
} b32_cache;

static const char version_string[] = "0.1.0";
const char *b32_version(void) { return version_string; }

/* ---- exits --------------------------------------------------------------- */

static uint32_t fault_eip(const b32_cpu *c)
{
    return c->cur ? c->cur->addr : c->eip;
}

void b32_raise_page_fault(b32_cpu *c, uint32_t addr, int write, int exec)
{
    c->exit.reason = B32_EXIT_PAGE_FAULT;
    c->exit.fault_addr = addr;
    c->exit.write = write;
    c->exit.exec = exec;
    c->exit.eip = fault_eip(c);
    c->eip = c->exit.eip;
    longjmp(*c->jb, 1);
}

void b32_raise(b32_cpu *c, b32_exit reason)
{
    c->exit.reason = reason;
    c->exit.eip = fault_eip(c);
    c->eip = c->exit.eip;
    longjmp(*c->jb, 1);
}

void b32_set_exit(b32_cpu *c, b32_exit reason, uint32_t eip)
{
    c->exit.reason = reason;
    c->exit.eip = eip;
}

/* ---- cache --------------------------------------------------------------- */

static void cache_flush(b32_cpu *c)
{
    memset(c->cache->hash, 0, sizeof c->cache->hash);
    c->cache->used = 0;
    c->code_gen = c->mem->code_gen;
    c->flush_req = 0;
    c->stats.flushes++;
    b32_jit_flush(c);
}

void b32_cpu_flush_code(b32_cpu *c)
{
    cache_flush(c);
}

static unsigned hash_eip(uint32_t eip)
{
    return (unsigned)((eip * 0x9E3779B1u) >> (32 - B32_HASH_BITS));
}

static b32_block *cache_find(b32_cpu *c, uint32_t eip)
{
    b32_block *b = c->cache->hash[hash_eip(eip)];
    while (b && b->eip != eip) b = b->hnext;
    return b;
}

static size_t block_bytes(uint32_t n)
{
    size_t s = sizeof(b32_block) + (n - 1) * sizeof(b32_insn);
    return (s + 15) & ~(size_t)15;
}

/* Decodes a block at eip. Faults if the very first instruction cannot be
 * fetched; later fetch faults just end the block. quiet: no fault and no
 * flush; NULL when it would take one. */
static b32_block *build_block_q(b32_cpu *c, uint32_t eip, int quiet)
{
    b32_cache *k = c->cache;
    b32_insn tmp[B32_BLOCK_MAX + 1];
    uint32_t n = 0, pc = eip;
    b32_block *b;
    size_t need;
    int ended = 0;
    uint32_t real;

    for (;;) {
        int r = b32_decode(c, pc, &tmp[n]);
        if (r < 0) {
            if (n == 0) {
                if (quiet) return NULL;
                c->cur = NULL;
                c->eip = eip;
                b32_raise_page_fault(c, tmp[0].imm, 0, 1);
            }
            break;
        }
        pc += tmp[n].len;
        n++;
        if (r > 0) { ended = 1; break; }
        if (n == B32_BLOCK_MAX) break;
    }
    real = n;
    /* Blocks that do not end in a control transfer get a jump to the next
     * address, so every block leaves eip set. Block properties are tracked
     * here rather than by comparing handler pointers, because a linker may
     * fold identical handlers into one address. */
    if (!ended) {
        memset(&tmp[n], 0, sizeof tmp[n]);
        tmp[n].fn = b32_h_goto;
        tmp[n].addr = pc;
        tmp[n].imm = pc;
        n++;
    }

    need = block_bytes(n);
    if (k->used + need > B32_ARENA_SIZE) {
        if (quiet) return NULL;
        cache_flush(c);
    }
    b = (b32_block *)(k->arena + k->used);
    k->used += need;
    b->eip = eip;
    b->end = pc;
    b->n = n;
    b->real = real;
    b->succ[0] = b->succ[1] = NULL;
    b->succ_eip[0] = b->succ_eip[1] = 0;
    b->jit = NULL;
    b->jit_tried = 0;
    memcpy(b->insn, tmp, n * sizeof(b32_insn));
    b->hnext = k->hash[hash_eip(eip)];
    k->hash[hash_eip(eip)] = b;

    /* Mark the pages so writes to them invalidate the cache. */
    {
        uint32_t pg, last = (pc - 1) >> 12;
        for (pg = eip >> 12; ; pg++) {
            b32_mem_code_built(c->mem, pg);
            if (pg == last) break;
        }
    }
    c->stats.blocks_built++;
    return b;
}

static b32_block *build_block(b32_cpu *c, uint32_t eip) { return build_block_q(c, eip, 0); }

/* The block at eip for the translator, which continues a block's host
 * code with that of the blocks it leads to: NULL when there is none to be
 * had without a fault or a flush. */
b32_block *b32_block_peek(b32_cpu *c, uint32_t eip)
{
    b32_block *b = cache_find(c, eip);
    return b ? b : build_block_q(c, eip, 1);
}

/* ---- public API ---------------------------------------------------------- */

b32_cpu *b32_cpu_create(b32_mem *mem)
{
    b32_cpu *c;
    if (!mem) return NULL;
    c = (b32_cpu *)calloc(1, sizeof *c);
    if (!c) return NULL;
    c->cache = (b32_cache *)calloc(1, sizeof *c->cache);
    if (c->cache) c->cache->arena = (uint8_t *)malloc(B32_ARENA_SIZE);
    if (!c->cache || !c->cache->arena) {
        if (c->cache) free(c->cache);
        free(c);
        return NULL;
    }
    c->mem = mem;
    c->mbase = mem->base;
    c->pflags = mem->pflags;
    c->code_gen = mem->code_gen;
    /* CPUID.1:EDX: FPU (0), TSC (4), CX8 (8), CMOV (15), MMX (23), FXSR (24),
     * SSE (25), SSE2 (26) */
    c->cpuid_features = (1u << 0) | (1u << 4) | (1u << 8) | (1u << 15) | (1u << 23) |
                        (1u << 24) | (1u << 25) | (1u << 26);
    c->hle_cur = -1;
    b32_cpu_reset(c);
    c->sibling = c;
    c->slice_end = ~(uint64_t)0;
    {
        const char *env = getenv("BRIDGE32_X87_POINTERS");
        c->x87_ptr_fault = !(env && env[0] == 'e');
        env = getenv("BRIDGE32_JIT");
        if (env && env[0] == '0') c->jit_off = 1;
        else b32_jit_create(c);
    }
    return c;
}

b32_cpu *b32_cpu_create_sibling(b32_cpu *of)
{
    b32_cpu *c = b32_cpu_create(of->mem);
    if (!c) return NULL;
    c->cpuid_features = of->cpuid_features;
    c->fp_model = of->fp_model;
    c->soft_fp = of->soft_fp;
    c->sentinel = of->sentinel;
    if (of->jit_off && !c->jit_off) b32_cpu_set_jit(c, 0);
    c->hle = of->hle;
    c->hle_count = of->hle_count;
    c->hle_cap = of->hle_cap;
    c->sibling = of->sibling;
    of->sibling = c;
    return c;
}

int b32_cpu_set_jit(b32_cpu *c, int enable)
{
    c->jit_off = (uint8_t)!enable;
    if (enable && !c->jit && !b32_jit_create(c)) return 0;
    if (c->jit) cache_flush(c);
    return enable && c->jit != NULL;
}

void b32_cpu_destroy(b32_cpu *c)
{
    if (!c) return;
    b32_jit_destroy(c);
    free(c->cache->arena);
    free(c->cache);
    if (c->sibling == c) {
        free(c->hle);
    } else {
        /* the others keep the table */
        b32_cpu *o = c->sibling;
        while (o->sibling != c) o = o->sibling;
        o->sibling = c->sibling;
    }
    free(c);
}

b32_mem *b32_cpu_mem(b32_cpu *c) { return c->mem; }

void b32_cpu_reset(b32_cpu *c)
{
    memset(c->r, 0, sizeof c->r);
    c->eip = 0;
    c->eflags = 0x202;
    c->cc_op = B32_CC_EAGER;
    c->cc_res = c->cc_a = c->cc_b = c->cc_cf = 0;
    memset(c->seg_base, 0, sizeof c->seg_base);
    /* Selectors as a 32-bit Windows process sees them. */
    c->seg_sel[B32_ES] = 0x23; c->seg_sel[B32_CS] = 0x1B; c->seg_sel[B32_SS] = 0x23;
    c->seg_sel[B32_DS] = 0x23; c->seg_sel[B32_FS] = 0x3B; c->seg_sel[B32_GS] = 0;
    c->sentinel = 0;
    c->stop_req &= ~B32_STOP_ONCE;
    b32_fpu_reset(c);
    c->mxcsr = 0x1F80;
    memset(c->xmm, 0, sizeof c->xmm);
}

uint32_t b32_cpu_get_reg(const b32_cpu *c, b32_reg r) { return (unsigned)r < 8 ? c->r[r] : 0; }
void b32_cpu_set_reg(b32_cpu *c, b32_reg r, uint32_t v) { if ((unsigned)r < 8) c->r[r] = v; }
uint32_t b32_cpu_get_eip(const b32_cpu *c) { return c->eip; }
void b32_cpu_set_eip(b32_cpu *c, uint32_t eip) { c->eip = eip; }
uint32_t b32_cpu_get_eflags(const b32_cpu *c) { return b32_get_eflags_full(c); }

void b32_cpu_set_eflags(b32_cpu *c, uint32_t v)
{
    const uint32_t keep = B32_FLAGS_STATUS | B32_FLAG_DF | B32_FLAG_NT | B32_FLAG_AC | B32_FLAG_ID;
    c->eflags = (v & keep) | B32_FLAG_IF | 2u;
    c->cc_op = B32_CC_EAGER;
}

void b32_cpu_set_seg_base(b32_cpu *c, b32_seg s, uint32_t base)
{
    if ((unsigned)s >= 6 || c->seg_base[s] == base) return;
    c->seg_base[s] = base;
    c->flush_req = 1;   /* translated code has the old base built in */
}
uint32_t b32_cpu_get_seg_base(const b32_cpu *c, b32_seg s) { return (unsigned)s < 6 ? c->seg_base[s] : 0; }
void b32_cpu_set_seg_sel(b32_cpu *c, b32_seg s, uint16_t sel) { if ((unsigned)s < 6) c->seg_sel[s] = sel; }
uint16_t b32_cpu_get_seg_sel(const b32_cpu *c, b32_seg s) { return (unsigned)s < 6 ? c->seg_sel[s] : 0; }
void b32_cpu_set_sentinel(b32_cpu *c, uint32_t addr)
{
    if (c->sentinel == addr) return;
    c->sentinel = addr;
    c->flush_req = 1;   /* translated code may jump straight to it */
}
void b32_cpu_stop(b32_cpu *c) { c->stop_req |= B32_STOP_ONCE; c->jit_limit = 0; }

void b32_cpu_get_stats(const b32_cpu *c, b32_cpu_stats *out) { *out = c->stats; }

/* ---- HLE ----------------------------------------------------------------- */

int b32_cpu_add_hle(b32_cpu *c, b32_raw_fn fn, void *user)
{
    if (!c || !fn) return -1;
    if (c->hle_count == c->hle_cap) {
        int cap = c->hle_cap ? c->hle_cap * 2 : 64;
        struct b32_hle_entry *n = (struct b32_hle_entry *)realloc(c->hle, (size_t)cap * sizeof *n);
        if (!n) return -1;
        c->hle = n;
        c->hle_cap = cap;
    }
    c->hle[c->hle_count].fn = fn;
    c->hle[c->hle_count].user = user;
    c->hle[c->hle_count].leaf = 0;
    c->hle[c->hle_count].park = 0;
    c->hle[c->hle_count].dfn = NULL;
    c->hle_count++;
    {
        b32_cpu *o;
        for (o = c->sibling; o != c; o = o->sibling) {
            o->hle = c->hle;
            o->hle_count = c->hle_count;
            o->hle_cap = c->hle_cap;
        }
    }
    return c->hle_count - 1;
}

unsigned b32_hle_thunk(uint8_t *out, int index, uint16_t pop_bytes)
{
    uint32_t i = (uint32_t)index;
    out[0] = 0x0F; out[1] = 0x3F;
    out[2] = (uint8_t)i; out[3] = (uint8_t)(i >> 8); out[4] = (uint8_t)(i >> 16); out[5] = (uint8_t)(i >> 24);
    if (pop_bytes == 0) { out[6] = 0xC3; return 7; }
    out[6] = 0xC2; out[7] = (uint8_t)pop_bytes; out[8] = (uint8_t)(pop_bytes >> 8);
    return 9;
}

uint32_t b32_hle_arg(b32_cpu *c, unsigned i)
{
    uint32_t v = 0;
    b32_mem_read(c->mem, c->r[B32_ESP] + c->seg_base[B32_SS] + 4 + 4 * i, &v, 4);
    return v;
}

void b32_cpu_request_exit(b32_cpu *c, b32_exit reason)
{
    c->exit.reason = reason;
    c->exit.eip = c->eip;
    c->exit.hle_index = c->hle_cur;
}

/* ---- run loop ------------------------------------------------------------ */

b32_exit b32_cpu_run(b32_cpu *c, uint64_t budget, b32_exit_info *info)
{
    jmp_buf jb;
    jmp_buf *volatile saved = c->jb;
    const b32_insn *volatile saved_cur = c->cur;
    const b32_insn *volatile saved_first = c->cur_first;
    volatile uint64_t saved_limit = c->jit_limit;
    b32_exit_info saved_exit = c->exit;
    volatile uint64_t start = c->stats.instructions;
    b32_block *volatile prev = NULL;

    /* Runs nest: an HLE callback may call back into the guest. The outer
     * run's state is saved here and put back on the way out. */
    b32_jit_unpark(c);   /* a nested run, from a host function called with the x87 parked */
    memset(&c->exit, 0, sizeof c->exit);
    c->exit.hle_index = -1;
    c->jb = &jb;
    c->cur = NULL;
    c->cur_first = NULL;

    if (setjmp(jb) == 0) {
        for (;;) {
            b32_block *b;
            uint32_t i, n;

            if (B32_UNLIKELY(c->stop_req)) {
                if ((c->stop_req & B32_STOP_SLICE) && c->stats.instructions >= c->slice_end && c->slice_fn) {
                    c->slice_fn(c, c->slice_user);
                    prev = NULL;
                }
                if (c->stop_req & (B32_STOP_ONCE | B32_STOP_DEAD)) {
                    c->stop_req &= ~B32_STOP_ONCE;
                    c->exit.reason = B32_EXIT_STOP;
                    c->exit.eip = c->eip;
                    break;
                }
            }
            if (c->sentinel && c->eip == c->sentinel) { c->exit.reason = B32_EXIT_SENTINEL; c->exit.eip = c->eip; break; }
            if (budget && c->stats.instructions - start >= budget) { c->exit.reason = B32_EXIT_BUDGET; c->exit.eip = c->eip; break; }
            if (B32_UNLIKELY(c->code_gen != c->mem->code_gen || c->flush_req)) { cache_flush(c); prev = NULL; }

            b = NULL;
            if (prev) {
                if (prev->succ_eip[0] == c->eip) b = prev->succ[0];
                else if (prev->succ_eip[1] == c->eip) b = prev->succ[1];
            }
            if (!b) {
                uint64_t flushes = c->stats.flushes;
                b = cache_find(c, c->eip);
                if (b) c->stats.block_hits++;
                else b = build_block(c, c->eip);
                /* a flush inside build_block frees prev */
                if (prev && flushes == c->stats.flushes) {
                    unsigned slot = prev->succ[0] ? 1 : 0;
                    prev->succ[slot] = b;
                    prev->succ_eip[slot] = c->eip;
                }
            }

            if (!b->jit_tried && c->jit && !c->jit_off) {
                if (b32_jit_compile(c, b) < 0) {
                    /* out of code space: start over with an empty cache */
                    cache_flush(c);
                    prev = NULL;
                    continue;
                }
            }
            if (b->jit && !c->jit_off) {
                /* Host code runs this block and those it leads to, until
                 * it needs the loop again. */
                const b32_insn *rest;
                /* slice_end: no limit, or the end of this thread's time slice */
                c->jit_limit = budget ? start + budget : c->slice_end;
                rest = b32_jit_run(c, b);
                c->cur = NULL;
                prev = NULL;
                if (rest) {
                    /* the block's last record, which host code leaves to
                     * the interpreter (it may run a nested call, so the
                     * block is not touched after it) */
                    c->cur_first = rest;
                    c->cur = rest;
                    rest->fn(c, rest);
                    c->cur = NULL;
                    c->stats.instructions++;
                }
                if (c->exit.reason != B32_EXIT_NONE) break;
                continue;
            }

            n = b->n;
            {
                /* A nested run inside an HLE call can flush the cache and
                 * reuse this block's memory, so take what is needed now. An
                 * HLE trap always ends its block, so nothing after it runs. */
                uint32_t real = b->real;
                uint64_t flushes = c->stats.flushes;
                c->cur_first = b->insn;
                for (i = 0; i < n; i++) {
                    c->cur = &b->insn[i];
                    b->insn[i].fn(c, &b->insn[i]);
                }
                c->cur = NULL;
                c->stats.instructions += real;
                prev = flushes == c->stats.flushes ? b : NULL;
            }
            if (c->exit.reason != B32_EXIT_NONE) break;
        }
    } else {
        /* A fault: the instructions before the faulting one retired. */
        b32_jit_sync(c);
        if (c->cur && c->cur_first) c->stats.instructions += (uint64_t)(c->cur - c->cur_first);
        c->cur = NULL;
    }

    c->jb = saved;
    c->cur = saved_cur;
    c->cur_first = saved_first;
    c->jit_limit = c->stop_req ? 0 : saved_limit;   /* an outer run of translated code comes back to its loop */
#if B32_HOST_X87
    if (c->host_cw_saved) {
#if B32_HOST_X87_ASM
        b32_x87_fldcw(c->host_cw);
#else
        __asm__ volatile("fldcw %0" : : "m"(c->host_cw));
#endif
        c->host_cw_saved = 0;
    }
#endif
    c->exit.executed = c->stats.instructions - start;
    if (info) *info = c->exit;
    {
        b32_exit reason = c->exit.reason;
        c->exit = saved_exit;
        return reason;
    }
}

b32_exit b32_cpu_step(b32_cpu *c, b32_exit_info *info)
{
    jmp_buf jb;
    jmp_buf *volatile saved = c->jb;
    b32_insn in;

    b32_jit_unpark(c);   /* a nested run, from a host function called with the x87 parked */
    memset(&c->exit, 0, sizeof c->exit);
    c->exit.hle_index = -1;
    c->jb = &jb;
    c->cur = NULL;
    if (setjmp(jb) == 0) {
        int r = b32_decode(c, c->eip, &in);
        if (r < 0) b32_raise_page_fault(c, in.imm, 0, 1);
        c->cur = &in;
        in.fn(c, &in);
        c->cur = NULL;
        c->stats.instructions++;
        if (r == 0) c->eip = in.addr + in.len;   /* non-branch: fall through */
        if (c->exit.reason == B32_EXIT_NONE) { c->exit.reason = B32_EXIT_BUDGET; c->exit.eip = c->eip; }
    }
    c->cur = NULL;
    c->jb = saved;
    c->exit.executed = 1;
    if (c->exit.reason == B32_EXIT_PAGE_FAULT || c->exit.reason == B32_EXIT_UD ||
        c->exit.reason == B32_EXIT_DE || c->exit.reason == B32_EXIT_GP)
        c->exit.executed = 0;
    if (info) *info = c->exit;
    return c->exit.reason;
}
