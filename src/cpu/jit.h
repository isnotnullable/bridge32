/*
 * JIT interface for the run loop (cpu.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_JIT_H
#define B32_JIT_H

#include "../b32_internal.h"

/* Creates the JIT state for a CPU (c->jit). Returns 0, and
 * leaves the JIT off, when the host cannot run it. */
int  b32_jit_create(b32_cpu *c);
void b32_jit_destroy(b32_cpu *c);

/* Drops all host code. Only between blocks, from the run loop. */
void b32_jit_flush(b32_cpu *c);

/* Translates a block. Returns 1 when b->jit is set, 0 when the block is
 * left to the interpreter, -1 when the code space is full (flush and try
 * again). */
int b32_jit_compile(b32_cpu *c, b32_block *b);
b32_block *b32_block_peek(b32_cpu *c, uint32_t eip);   /* cpu.c */

/* Runs host code from block b until it leaves translated code. Returns NULL
 * with c->eip set, or the record of a block's last instruction, which the
 * run loop must execute itself (an HLE call, int, hlt, ...); c->eip is then
 * that block's start, as the interpreter would have it. */
const b32_insn *b32_jit_run(b32_cpu *c, b32_block *b);

/* After a fault left host code by longjmp: takes back whatever guest state
 * (x87, xmm, MXCSR) was still in the host's registers. */
void b32_jit_sync(b32_cpu *c);

/* Inside a host function called with the guest's x87 state parked
 * (b32_hle_entry.park): takes that state back, before C code looks at it
 * or runs guest code. Does nothing otherwise. */
void b32_jit_unpark(b32_cpu *c);

#endif /* B32_JIT_H */
