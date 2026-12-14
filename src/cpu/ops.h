/*
 * Handler tables the decoder picks from. The handlers themselves are static
 * in ops_int.c; the decoder only sees these tables.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Size index everywhere: 0 = 8-bit, 1 = 16-bit, 2 = 32-bit.
 * Memory index: 0 = register operand, 1 = memory operand.
 */
#ifndef B32_OPS_H
#define B32_OPS_H

#include "../b32_internal.h"

typedef struct b32_ops {
    /* ALU group (add or adc sbb and sub xor cmp) */
    b32_handler alu_rm_r[8][3][2];   /* op Eb/Ev, Gb/Gv           */
    b32_handler alu_r_rm[8][3][2];   /* op Gb/Gv, Eb/Ev           */
    b32_handler alu_rm_i[8][3][2];   /* op Eb/Ev, imm (imm holds the value) */
    b32_handler test_rm_r[3][2];
    b32_handler test_rm_i[3][2];

    b32_handler mov_rm_r[3][2];      /* mov Ev, Gv                */
    b32_handler mov_r_rm[3][2];      /* mov Gv, Ev                */
    b32_handler mov_rm_i[3][2];      /* mov Ev, imm               */
    b32_handler movzx[2][3][2];      /* [src 0=8,1=16][dst size][mem] */
    b32_handler movsx[2][3][2];
    b32_handler lea[3];
    b32_handler xchg_rm_r[3][2];
    b32_handler xadd[3][2];
    b32_handler cmpxchg[3][2];
    b32_handler cmpxchg8b;
    b32_handler bswap;

    b32_handler inc_rm[3][2];
    b32_handler dec_rm[3][2];
    b32_handler grp3[3][2];          /* not neg mul imul div idiv by in->op */
    b32_handler imul_r_rm[3][2];     /* imul Gv, Ev (and the 3-operand form, imm in in->imm, op = 1) */
    b32_handler shift[3][2];         /* group 2: in->op = kind, imm2 = 1 means count in CL */
    b32_handler shld[3][2];          /* in->op: 0 shld, 1 shrd; imm2 = 1 means CL */
    b32_handler bt_rm_r[3][2];       /* in->op: 0 bt 1 bts 2 btr 3 btc */
    b32_handler bt_rm_i[3][2];
    b32_handler bsf[3][2];           /* in->op: 0 bsf 1 bsr */
    b32_handler setcc[2];            /* by mem */
    b32_handler cmovcc[3][2];

    b32_handler push_r[3];           /* push reg (16 or 32) */
    b32_handler pop_r[3];
    b32_handler push_i[3];
    b32_handler push_rm[3][2];
    b32_handler pop_rm[3][2];
    b32_handler pusha[3];
    b32_handler popa[3];
    b32_handler pushf[3];
    b32_handler popf[3];
    b32_handler push_seg[3];
    b32_handler pop_seg[3];
    b32_handler mov_rm_seg[2];
    b32_handler mov_seg_rm[2];
    b32_handler enter[3];
    b32_handler leave[3];

    b32_handler jcc;                 /* in->op = cc, in->imm = target       */
    b32_handler jmp;                 /* in->imm = target                    */
    b32_handler jmp_rm[3][2];
    b32_handler call[3];
    b32_handler call_rm[3][2];
    b32_handler ret[3];              /* in->imm = bytes to pop after eip    */
    b32_handler loop;                /* in->op: 0 loopne 1 loope 2 loop 3 jecxz */

    b32_handler strop[6][3];         /* movs cmps stos lods scas, by size; [5] unused */

    b32_handler mov_moffs_load[3];   /* mov al/ax/eax, [moffs] */
    b32_handler mov_moffs_store[3];
    b32_handler mov_r_i[3];          /* mov reg, imm */
    b32_handler xchg_eax_r[3];
    b32_handler inc_r[3];
    b32_handler dec_r[3];

    b32_handler cbw[3];              /* cbw / cwde */
    b32_handler cwd[3];              /* cwd / cdq */
    b32_handler lahf, sahf, cmc, clc, stc, cld, std_, salc, xlat;
    b32_handler daa, das, aaa, aas, aam, aad;
    b32_handler nop, cpuid, rdtsc;
    b32_handler int_n, into, hlt, gp, bound[3];
    b32_handler hle;                 /* 0F 3F id: call host function in->imm */
} b32_ops;

extern const b32_ops b32_ops_tab;

#endif /* B32_OPS_H */
