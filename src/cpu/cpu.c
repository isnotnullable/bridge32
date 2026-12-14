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

#include <stdlib.h>

#define B32_BLOCK_MAX   64
#define B32_HASH_BITS   14
#define B32_HASH_SIZE   (1u << B32_HASH_BITS)
#define B32_ARENA_SIZE  (8u << 20)

struct b32_block {
    uint32_t   eip;
    uint32_t   end;          /* address just past the last instruction      */
    b32_block *hnext;        /* hash chain                                  */
    b32_block *succ[2];      /* cached successors                           */
    uint32_t   succ_eip[2];
    uint32_t   n;
    b32_insn   insn[1];      /* n entries                                   */
};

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
    c->stats.flushes++;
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
 * fetched; later fetch faults just end the block. */
static b32_block *build_block(b32_cpu *c, uint32_t eip)
{
    b32_cache *k = c->cache;
    b32_insn tmp[B32_BLOCK_MAX + 1];
    uint32_t n = 0, pc = eip, i;
    b32_block *b;
    size_t need;

    for (;;) {
        int r = b32_decode(c, pc, &tmp[n]);
        if (r < 0) {
            if (n == 0) {
                c->cur = NULL;
                c->eip = eip;
                b32_raise_page_fault(c, tmp[0].imm, 0, 1);
            }
            break;
        }
        pc += tmp[n].len;
        n++;
        if (r > 0 || n == B32_BLOCK_MAX) break;
    }
    /* Blocks that do not end in a control transfer get a jump to the next
     * address, so every block leaves eip set. */
    if (tmp[n - 1].fn == NULL) tmp[n - 1].fn = b32_h_ud;
    {
        const b32_insn *last = &tmp[n - 1];
        int ends = 0;
        if (last->fn == b32_ops_tab.jcc || last->fn == b32_ops_tab.jmp ||
            last->fn == b32_ops_tab.loop || last->fn == b32_h_ud ||
            last->fn == b32_ops_tab.int_n || last->fn == b32_ops_tab.into ||
            last->fn == b32_ops_tab.hlt || last->fn == b32_ops_tab.gp)
            ends = 1;
        for (i = 0; !ends && i < 3; i++)
            if (last->fn == b32_ops_tab.ret[i] || last->fn == b32_ops_tab.call[i] ||
                last->fn == b32_ops_tab.bound[i] ||
                last->fn == b32_ops_tab.jmp_rm[i][0] || last->fn == b32_ops_tab.jmp_rm[i][1] ||
                last->fn == b32_ops_tab.call_rm[i][0] || last->fn == b32_ops_tab.call_rm[i][1])
                ends = 1;
        if (!ends) {
            memset(&tmp[n], 0, sizeof tmp[n]);
            tmp[n].fn = b32_h_goto;
            tmp[n].addr = pc;
            tmp[n].imm = pc;
            n++;
        }
    }

    need = block_bytes(n);
    if (k->used + need > B32_ARENA_SIZE) cache_flush(c);
    b = (b32_block *)(k->arena + k->used);
    k->used += need;
    b->eip = eip;
    b->end = pc;
    b->n = n;
    b->succ[0] = b->succ[1] = NULL;
    b->succ_eip[0] = b->succ_eip[1] = 0;
    memcpy(b->insn, tmp, n * sizeof(b32_insn));
    b->hnext = k->hash[hash_eip(eip)];
    k->hash[hash_eip(eip)] = b;

    /* Mark the pages so writes to them invalidate the cache. */
    {
        uint32_t pg, last = (pc - 1) >> 12;
        for (pg = eip >> 12; ; pg++) {
            c->pflags[pg] |= B32_PF_CODE;
            if (pg == last) break;
        }
    }
    c->stats.blocks_built++;
    return b;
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
    /* CPUID.1:EDX: TSC (4), CX8 (8), CMOV (15). FPU, MMX, SSE and SSE2 are
     * added as those units land. */
    c->cpuid_features = (1u << 4) | (1u << 8) | (1u << 15);
    b32_cpu_reset(c);
    return c;
}

void b32_cpu_destroy(b32_cpu *c)
{
    if (!c) return;
    free(c->cache->arena);
    free(c->cache);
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
    c->stop_req = 0;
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

void b32_cpu_set_seg_base(b32_cpu *c, b32_seg s, uint32_t base) { if ((unsigned)s < 6) c->seg_base[s] = base; }
uint32_t b32_cpu_get_seg_base(const b32_cpu *c, b32_seg s) { return (unsigned)s < 6 ? c->seg_base[s] : 0; }
void b32_cpu_set_seg_sel(b32_cpu *c, b32_seg s, uint16_t sel) { if ((unsigned)s < 6) c->seg_sel[s] = sel; }
uint16_t b32_cpu_get_seg_sel(const b32_cpu *c, b32_seg s) { return (unsigned)s < 6 ? c->seg_sel[s] : 0; }
void b32_cpu_set_sentinel(b32_cpu *c, uint32_t addr) { c->sentinel = addr; }
void b32_cpu_stop(b32_cpu *c) { c->stop_req = 1; }

void b32_cpu_get_stats(const b32_cpu *c, b32_cpu_stats *out) { *out = c->stats; }

/* ---- run loop ------------------------------------------------------------ */

b32_exit b32_cpu_run(b32_cpu *c, uint64_t budget, b32_exit_info *info)
{
    jmp_buf jb;
    jmp_buf *volatile saved = c->jb;
    volatile uint64_t start = c->stats.instructions;
    b32_block *volatile prev = NULL;
    b32_block *volatile cur_b = NULL;

    memset(&c->exit, 0, sizeof c->exit);
    c->jb = &jb;
    c->cur = NULL;

    if (setjmp(jb) == 0) {
        for (;;) {
            b32_block *b;
            uint32_t i, n;

            if (c->stop_req) { c->stop_req = 0; c->exit.reason = B32_EXIT_STOP; c->exit.eip = c->eip; break; }
            if (c->sentinel && c->eip == c->sentinel) { c->exit.reason = B32_EXIT_SENTINEL; c->exit.eip = c->eip; break; }
            if (budget && c->stats.instructions - start >= budget) { c->exit.reason = B32_EXIT_BUDGET; c->exit.eip = c->eip; break; }
            if (B32_UNLIKELY(c->code_gen != c->mem->code_gen)) { cache_flush(c); prev = NULL; }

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

            cur_b = b;
            n = b->n;
            for (i = 0; i < n; i++) {
                c->cur = &b->insn[i];
                b->insn[i].fn(c, &b->insn[i]);
            }
            c->cur = NULL;
            c->stats.instructions += n - (b->insn[n - 1].fn == b32_h_goto ? 1 : 0);
            prev = b;
            if (c->exit.reason != B32_EXIT_NONE) break;
        }
    } else {
        /* A fault: the instructions before the faulting one retired. */
        if (c->cur && cur_b) c->stats.instructions += (uint64_t)(c->cur - cur_b->insn);
        c->cur = NULL;
    }

    c->jb = saved;
    c->exit.executed = c->stats.instructions - start;
    if (info) *info = c->exit;
    return c->exit.reason;
}

b32_exit b32_cpu_step(b32_cpu *c, b32_exit_info *info)
{
    jmp_buf jb;
    jmp_buf *volatile saved = c->jb;
    b32_insn in;

    memset(&c->exit, 0, sizeof c->exit);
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
