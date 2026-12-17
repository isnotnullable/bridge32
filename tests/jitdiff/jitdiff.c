/*
 * b32_jitdiff: random multi-instruction programs, run by the interpreter
 * and by the JIT, must end in the same state.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Usage: b32_jitdiff [-n PROGRAMS] [-seed S] [-v]
 *
 * The vector tests (tests/insn) check each instruction alone, as the first
 * instruction of a block. What the JIT does across instructions (which
 * flags it keeps in host registers, which lazy-flag stores it leaves out,
 * how a fault in the middle of a block sees the state before it) needs
 * sequences. Each program is up to 40 instructions from a set whose
 * results are fully defined, with conditional jumps, flag reads (adc, sbb,
 * setcc, cmovcc, pushf), memory reads, writes and read-modify-writes of
 * every size, x87 code (which checks the x87 state the JIT keeps on the
 * host and the fip/fop stores it defers), SSE and SSE2 code on xmm
 * registers (which the JIT also keeps on the host), MMX code (whose mm
 * registers are the x87 registers) and sometimes an access that
 * takes the JIT's slow path: a load from an unmapped page, a store to a
 * read-only page, an access that runs over the end of a page into an
 * unmapped one (all three fault), or a store into the page the program
 * itself runs from (which does not, but drops the translated code). The
 * comparison covers the exit, eip, registers, eflags (AF aside: shifts
 * leave it undefined and Intel and AMD hosts set it differently, so pushf
 * results are masked in the register and on the stack), the data area, the
 * stack and the FXSAVE image.
 */
#include "bridge32/bridge32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum {
    CODE = 0x10000, CODE_SIZE = 0x10000,
    DATA = 0x20000, DATA_SIZE = 0x1000,
    STACK = 0x30000, STACK_SIZE = 0x10000,
    RDONLY = 0x40000, RDONLY_SIZE = 0x1000,
    UNMAPPED = 0x50000,
    CROSS = 0x60000, CROSS_SIZE = 0x2000          /* two pages: accesses across their boundary */
};
/* the last page of the 4 GiB: register + displacement sums that wrap around */
#define TOP 0xFFFFF000u
#define TOP_SIZE 0x1000u
enum { EAX, ECX, EDX, EBX, ESP, EBP, ESI, EDI };
#define FLAGS_CMP (0x0001u | 0x0004u | 0x0040u | 0x0080u | 0x0400u | 0x0800u)   /* CF PF ZF SF DF OF */

static uint64_t rng;
static uint32_t rnd(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return (uint32_t)(rng >> 16);
}
static uint32_t pick(uint32_t n) { return rnd() % n; }

/* registers a program may change: not ebx (data pointer), esp, ebp */
static const int free_regs[5] = { EAX, ECX, EDX, ESI, EDI };
static int freg(void) { return free_regs[pick(5)]; }

typedef struct { uint8_t b[24]; int n; } insn;
static void put(insn *i, unsigned v) { i->b[i->n++] = (uint8_t)v; }
static void put32(insn *i, uint32_t v) { put(i, v); put(i, v >> 8); put(i, v >> 16); put(i, v >> 24); }
static uint32_t rimm(void)
{
    switch (pick(4)) {
    case 0: return 0;
    case 1: return 1u << pick(32);
    case 2: return 0x7FFFFFFFu + pick(3);
    default: return rnd() | (rnd() << 16);
    }
}

/* ModRM and displacement of a memory operand: [ebx+d8] in the data page,
 * or, when hard is set, an absolute address that takes the slow path. */
static void memop(insn *i, unsigned reg, int hard)
{
    if (!hard) { put(i, 0x43u | reg << 3); put(i, pick(120)); return; }
    put(i, 0x05u | reg << 3);
    switch (pick(6)) {
    case 0: put32(i, RDONLY + pick(200)); break;                   /* stores fault */
    case 1: put32(i, DATA + DATA_SIZE - 1 - pick(3)); break;       /* runs into an unmapped page */
    case 2: put32(i, CODE + 0x8000 + pick(64)); break;             /* the code page */
    case 3: put32(i, UNMAPPED + pick(64)); break;
    default: put32(i, CROSS + 0x1000 - 1 - pick(3)); break;        /* across two pages: no fault */
    }
}

/* An SSE instruction: [pfx] 0F op with xmm operands, or one with a general
 * register or a store. Memory operands are [ebx+d8]; an operand that must
 * be aligned sometimes is not (which faults). */
static void gen_sse(insn *i, int allow_fault)
{
    /* pfx, opcode, memory bytes (16 | 0x80: aligned; 0: register form only), has imm8 */
    static const uint8_t ops[][4] = {
        { 0, 0x58, 0x90, 0 }, { 0, 0x59, 0x90, 0 }, { 0, 0x5C, 0x90, 0 }, { 0, 0x5E, 0x90, 0 },
        { 0, 0x5D, 0x90, 0 }, { 0, 0x5F, 0x90, 0 }, { 0, 0x51, 0x90, 0 }, { 0, 0x54, 0x90, 0 },
        { 0, 0x55, 0x90, 0 }, { 0, 0x56, 0x90, 0 }, { 0, 0x57, 0x90, 0 }, { 0, 0x14, 0x90, 0 },
        { 0, 0x15, 0x90, 0 }, { 0, 0xC6, 0x90, 1 }, { 0, 0xC2, 0x90, 2 }, { 0, 0x5A, 8, 0 },
        { 0, 0x5B, 0x90, 0 }, { 0, 0x10, 16, 0 }, { 0, 0x28, 0x90, 0 }, { 0, 0x12, 8, 0 }, { 0, 0x16, 8, 0 },
        { 0x66, 0x58, 0x90, 0 }, { 0x66, 0x59, 0x90, 0 }, { 0x66, 0x5C, 0x90, 0 }, { 0x66, 0x5E, 0x90, 0 },
        { 0x66, 0x5D, 0x90, 0 }, { 0x66, 0x5F, 0x90, 0 }, { 0x66, 0x51, 0x90, 0 }, { 0x66, 0x54, 0x90, 0 },
        { 0x66, 0x57, 0x90, 0 }, { 0x66, 0x14, 0x90, 0 }, { 0x66, 0x15, 0x90, 0 }, { 0x66, 0xC6, 0x90, 1 },
        { 0x66, 0xC2, 0x90, 2 }, { 0x66, 0x5A, 0x90, 0 }, { 0x66, 0x5B, 0x90, 0 }, { 0x66, 0xE6, 0x90, 0 },
        { 0x66, 0x6F, 0x90, 0 }, { 0x66, 0x70, 0x90, 1 }, { 0x66, 0x60, 0x90, 0 }, { 0x66, 0x61, 0x90, 0 },
        { 0x66, 0x62, 0x90, 0 }, { 0x66, 0x63, 0x90, 0 }, { 0x66, 0x64, 0x90, 0 }, { 0x66, 0x67, 0x90, 0 },
        { 0x66, 0x68, 0x90, 0 }, { 0x66, 0x6B, 0x90, 0 }, { 0x66, 0x6C, 0x90, 0 }, { 0x66, 0x6D, 0x90, 0 },
        { 0x66, 0x74, 0x90, 0 }, { 0x66, 0x75, 0x90, 0 }, { 0x66, 0x76, 0x90, 0 }, { 0x66, 0xD4, 0x90, 0 },
        { 0x66, 0xD5, 0x90, 0 }, { 0x66, 0xDB, 0x90, 0 }, { 0x66, 0xDF, 0x90, 0 }, { 0x66, 0xEB, 0x90, 0 },
        { 0x66, 0xEF, 0x90, 0 }, { 0x66, 0xF4, 0x90, 0 }, { 0x66, 0xF8, 0x90, 0 }, { 0x66, 0xFA, 0x90, 0 },
        { 0x66, 0xFC, 0x90, 0 }, { 0x66, 0xFE, 0x90, 0 }, { 0x66, 0xD2, 0x90, 0 }, { 0x66, 0xE2, 0x90, 0 },
        { 0x66, 0xF2, 0x90, 0 }, { 0x66, 0xDA, 0x90, 0 }, { 0x66, 0xEE, 0x90, 0 }, { 0x66, 0xE0, 0x90, 0 },
        { 0xF3, 0x58, 4, 0 }, { 0xF3, 0x59, 4, 0 }, { 0xF3, 0x5C, 4, 0 }, { 0xF3, 0x5E, 4, 0 },
        { 0xF3, 0x5D, 4, 0 }, { 0xF3, 0x5F, 4, 0 }, { 0xF3, 0x51, 4, 0 }, { 0xF3, 0x5A, 4, 0 },
        { 0xF3, 0x5B, 0x90, 0 }, { 0xF3, 0xE6, 8, 0 }, { 0xF3, 0x10, 4, 0 }, { 0xF3, 0x7E, 8, 0 },
        { 0xF3, 0x6F, 16, 0 }, { 0xF3, 0x70, 0x90, 1 }, { 0xF3, 0xC2, 4, 2 },
        { 0xF2, 0x58, 8, 0 }, { 0xF2, 0x59, 8, 0 }, { 0xF2, 0x5C, 8, 0 }, { 0xF2, 0x5E, 8, 0 },
        { 0xF2, 0x5D, 8, 0 }, { 0xF2, 0x5F, 8, 0 }, { 0xF2, 0x51, 8, 0 }, { 0xF2, 0x5A, 8, 0 },
        { 0xF2, 0xE6, 0x90, 0 }, { 0xF2, 0x10, 8, 0 }, { 0xF2, 0x70, 0x90, 1 }, { 0xF2, 0xC2, 8, 2 },
        { 0, 0x2E, 4, 0 }, { 0, 0x2F, 4, 0 }, { 0x66, 0x2E, 8, 0 }, { 0x66, 0x2F, 8, 0 },
    };
    /* stores: pfx, opcode, aligned */
    static const uint8_t st[][3] = {
        { 0, 0x11, 0 }, { 0, 0x29, 1 }, { 0xF3, 0x11, 0 }, { 0xF2, 0x11, 0 }, { 0, 0x13, 0 }, { 0, 0x17, 0 },
        { 0x66, 0xD6, 0 }, { 0x66, 0x7E, 0 }, { 0x66, 0x7F, 1 }, { 0xF3, 0x7F, 0 }, { 0, 0x2B, 1 }
    };
    unsigned x = pick(8), y = pick(8), g = (unsigned)freg(), k;
    i->n = 0;
    switch (pick(16)) {
    case 0: case 1: {                                 /* a store */
        unsigned d8 = pick(100);
        k = pick(sizeof st / sizeof st[0]);
        if (st[k][2] && !(allow_fault && pick(10) == 0)) d8 &= ~15u;
        if (st[k][0]) put(i, st[k][0]);
        put(i, 0x0F); put(i, st[k][1]); put(i, 0x43u | x << 3); put(i, d8);
        return;
    }
    case 2:                                           /* general registers */
        switch (pick(11)) {
        case 10: put(i, 0x0F); put(i, 0xC3); put(i, 0x43u | g << 3); put(i, pick(120)); break;      /* movnti */
        case 0: put(i, 0x66); put(i, 0x0F); put(i, 0x6E); put(i, 0xC0u | x << 3 | g); break;        /* movd x, r */
        case 1: put(i, 0x66); put(i, 0x0F); put(i, 0x7E); put(i, 0xC0u | x << 3 | g); break;        /* movd r, x */
        case 2: put(i, pick(2) ? 0xF3 : 0xF2); put(i, 0x0F); put(i, 0x2A); put(i, 0xC0u | x << 3 | g); break;
        case 3: put(i, pick(2) ? 0xF3 : 0xF2); put(i, 0x0F); put(i, 0x2Cu + pick(2)); put(i, 0xC0u | g << 3 | x); break;
        case 4: if (pick(2)) put(i, 0x66);
                put(i, 0x0F); put(i, 0x50); put(i, 0xC0u | g << 3 | x); break;                      /* movmskps / pd */
        case 5: put(i, 0x66); put(i, 0x0F); put(i, 0xD7); put(i, 0xC0u | g << 3 | x); break;        /* pmovmskb */
        case 6: put(i, 0x66); put(i, 0x0F); put(i, 0xC5); put(i, 0xC0u | g << 3 | x); put(i, rnd()); break;
        case 7: put(i, 0x66); put(i, 0x0F); put(i, 0xC4); put(i, 0xC0u | x << 3 | g); put(i, rnd()); break;
        case 8: put(i, 0x66); put(i, 0x0F); put(i, 0x6E); put(i, 0x43u | x << 3); put(i, pick(120)); break;
        default: put(i, pick(2) ? 0xF3 : 0xF2); put(i, 0x0F); put(i, 0x2Cu + pick(2));
                 put(i, 0x43u | g << 3); put(i, pick(120)); break;
        }
        return;
    case 3: {                                         /* shifts by imm8 */
        static const uint8_t sh[8][2] = { { 0x71, 2 }, { 0x71, 4 }, { 0x71, 6 }, { 0x72, 2 }, { 0x72, 4 },
                                          { 0x72, 6 }, { 0x73, 2 }, { 0x73, 6 } };
        k = pick(10);
        put(i, 0x66); put(i, 0x0F);
        if (k < 8) { put(i, sh[k][0]); put(i, 0xC0u | (unsigned)sh[k][1] << 3 | x); put(i, pick(70)); }
        else { put(i, 0x73); put(i, 0xC0u | (k == 8 ? 3u : 7u) << 3 | x); put(i, pick(20)); }
        return;
    }
    case 4: case 5:                                   /* load some data first */
        put(i, 0x0F); put(i, 0x10); put(i, 0x43u | x << 3); put(i, pick(100));
        return;
    default:
        k = pick(sizeof ops / sizeof ops[0]);
        if (ops[k][0]) put(i, ops[k][0]);
        put(i, 0x0F); put(i, ops[k][1]);
        if (ops[k][2] && pick(3) == 0) {
            unsigned d8 = pick(100);
            if ((ops[k][2] & 0x80) && !(allow_fault && pick(10) == 0)) d8 &= ~15u;
            put(i, 0x43u | x << 3); put(i, d8);
        } else {
            put(i, 0xC0u | x << 3 | y);
        }
        if (ops[k][3] == 1) put(i, rnd());
        else if (ops[k][3] == 2) put(i, pick(8));
        return;
    }
}

/* An MMX instruction. The mm registers are the x87 registers, so these mix
 * with the x87 code of the other cases: an MMX instruction sets TOP to 0
 * and every tag to valid, emms empties them, and an x87 push after MMX code
 * without emms overflows the stack. Memory operands are [ebx+d8], or one
 * that takes the slow path. */
static void gen_mmx(insn *i, int allow_fault)
{
    /* opcodes of mm, mm/m64 forms */
    static const uint8_t ops[] = {
        0xD1, 0xD2, 0xD3, 0xD4, 0xD5, 0xD8, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF,
        0xE0, 0xE1, 0xE2, 0xE3, 0xE4, 0xE5, 0xE8, 0xE9, 0xEA, 0xEB, 0xEC, 0xED, 0xEE, 0xEF,
        0xF1, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF8, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE,
        0x60, 0x61, 0x62, 0x63, 0x64, 0x65, 0x66, 0x67, 0x68, 0x69, 0x6A, 0x6B, 0x74, 0x75, 0x76,
        0x6F
    };
    unsigned x = pick(8), y = pick(8), g = (unsigned)freg();
    int hard = allow_fault && pick(8) == 0;
    i->n = 0;
    switch (pick(24)) {
    case 0: case 1:                                   /* emms */
        put(i, 0x0F); put(i, 0x77);
        return;
    case 2: {                                         /* shifts by imm8 */
        static const uint8_t sh[8][2] = { { 0x71, 2 }, { 0x71, 4 }, { 0x71, 6 }, { 0x72, 2 }, { 0x72, 4 },
                                          { 0x72, 6 }, { 0x73, 2 }, { 0x73, 6 } };
        unsigned k = pick(8);
        put(i, 0x0F); put(i, sh[k][0]); put(i, 0xC0u | (unsigned)sh[k][1] << 3 | x); put(i, pick(70));
        return;
    }
    case 3:                                           /* movd mm, r / m32 */
        put(i, 0x0F); put(i, 0x6E);
        if (pick(3)) put(i, 0xC0u | x << 3 | g); else memop(i, x, hard);
        return;
    case 4:                                           /* movd r / m32, mm */
        put(i, 0x0F); put(i, 0x7E);
        if (pick(3)) put(i, 0xC0u | x << 3 | g); else memop(i, x, hard);
        return;
    case 5:                                           /* movq m64, mm; movntq */
        put(i, 0x0F); put(i, pick(4) ? 0x7F : 0xE7);
        memop(i, x, hard);
        return;
    case 6:                                           /* movq mm, mm (the store form) */
        put(i, 0x0F); put(i, 0x7F); put(i, 0xC0u | x << 3 | y);
        return;
    case 7:                                           /* pshufw */
        put(i, 0x0F); put(i, 0x70);
        if (pick(3)) put(i, 0xC0u | x << 3 | y); else memop(i, x, hard);
        put(i, rnd());
        return;
    case 8:                                           /* pinsrw mm, r32 / m16 */
        put(i, 0x0F); put(i, 0xC4);
        if (pick(3)) put(i, 0xC0u | x << 3 | g); else memop(i, x, hard);
        put(i, rnd());
        return;
    case 9:                                           /* pextrw r32, mm; pmovmskb */
        put(i, 0x0F);
        if (pick(2)) { put(i, 0xC5); put(i, 0xC0u | g << 3 | x); put(i, rnd()); }
        else { put(i, 0xD7); put(i, 0xC0u | g << 3 | x); }
        return;
    case 10:                                          /* movq2dq xmm, mm / movdq2q mm, xmm */
        put(i, pick(2) ? 0xF3 : 0xF2); put(i, 0x0F); put(i, 0xD6); put(i, 0xC0u | x << 3 | y);
        return;
    case 11: {                                        /* conversions between mm and xmm */
        unsigned k = pick(6), pd = k & 1;
        if (pd) put(i, 0x66);
        put(i, 0x0F); put(i, k < 2 ? 0x2A : k < 4 ? 0x2D : 0x2C);
        if (pick(3)) put(i, 0xC0u | x << 3 | y);
        else {
            unsigned d8 = pick(100);
            if (pd && k >= 2 && !(allow_fault && pick(10) == 0)) d8 &= ~15u;   /* cvtpd2pi m128: aligned */
            put(i, 0x43u | x << 3); put(i, d8);
        }
        return;
    }
    case 12:                                          /* maskmovq (the handler's), to [edi] in the data page */
        put(i, 0xBF); put32(i, DATA + 8 * pick(DATA_SIZE / 8));
        put(i, 0x0F); put(i, 0xF7); put(i, 0xC0u | x << 3 | y);
        return;
    default:                                          /* arithmetic, logic, compares, packs, moves */
        put(i, 0x0F); put(i, ops[pick(sizeof ops)]);
        if (pick(3)) put(i, 0xC0u | x << 3 | y); else memop(i, x, hard);
        return;
    }
}

/* One instruction. allow_fault: it may be the faulting load. */
static void gen(insn *i, int allow_fault)
{
    int d = freg(), s = freg();
    i->n = 0;
    switch (pick(56)) {
    case 50: case 51: case 52: case 53: case 54: case 55: gen_mmx(i, allow_fault); return;
    case 48: case 49: {
        /* A register near 0 or near 4 GiB, then an operand at that register
         * plus a small displacement. Below 0 the sum wraps into the last
         * page, which is mapped; past 4 GiB it wraps into page 0, which
         * never is. */
        static const uint8_t ops[][2] = {
            { 0x8B, 0 }, { 0x89, 0 }, { 0x03, 0 }, { 0x01, 0 }, { 0x8A, 0 }, { 0x88, 0 }, { 0x3B, 0 },
            { 0xD9, 0x80 }, { 0xD9, 0x83 }, { 0xDB, 0x80 }, { 0xDD, 0x82 },   /* fld m32, fstp m32, fild m32, fst m64 */
            { 0xD9, 0x87 }, { 0xD9, 0x85 },                                   /* fnstcw, fldcw: they leave fdp alone */
            { 0x10, 0x40 }, { 0x11, 0x40 }                                     /* movss load, store */
        };
        const uint8_t *o = ops[pick(15)];
        int32_t disp;
        uint32_t base;
        unsigned reg = (o[1] & 0x80) ? (o[1] & 7u) : (o[1] & 0x40) ? pick(8) : (unsigned)s;
        switch (allow_fault ? pick(4) : 0) {
        case 0: base = pick(24); disp = -32 - (int32_t)pick(200); break;           /* into the last page */
        case 1: base = 0xFFFFFFF0u + pick(16); disp = (int32_t)pick(40); break;     /* page 0, or still inside */
        case 2: base = 0xFFFFFFFCu + pick(4); disp = (int32_t)pick(4); break;       /* runs over the end */
        default: base = pick(8); disp = -1 - (int32_t)pick(8); break;               /* starts at the very end */
        }
        put(i, 0xB8u + (unsigned)d); put32(i, base);
        /* an x87 operand before it: the slow path has to know its address (fdp) */
        if ((o[1] & 0x80) && pick(2)) { put(i, 0xD9); put(i, 0x43); put(i, pick(120)); }
        if (o[1] & 0x40) { put(i, 0xF3); put(i, 0x0F); }
        put(i, o[0]);
        if (pick(2) && disp >= -128 && disp < 128) { put(i, 0x40u | reg << 3 | (unsigned)d); put(i, (unsigned)disp & 0xFF); }
        else { put(i, 0x80u | reg << 3 | (unsigned)d); put32(i, (uint32_t)disp); }
        return;
    }
    case 42: case 43: case 44: case 45: case 46: case 47: gen_sse(i, allow_fault); return;
    case 34: case 35: case 36: {                                                      /* byte registers */
        static const uint8_t bd[6] = { 0, 1, 2, 4, 5, 6 };   /* al cl dl ah ch dh: ebx is the data pointer */
        static const uint8_t k5[5] = { 0, 1, 4, 5, 7 };
        unsigned bdst = bd[pick(6)], bsrc = pick(8);
        int hard = allow_fault && pick(8) == 0;
        switch (pick(18)) {
        case 0: put(i, pick(8) << 3); put(i, 0xC0u | bsrc << 3 | bdst); break;        /* alu r8, r8 */
        case 1: put(i, pick(8) << 3 | 2); put(i, 0xC0u | bdst << 3 | bsrc); break;
        case 2: put(i, 0x80); put(i, 0xC0u | pick(8) << 3 | bdst); put(i, rimm()); break;
        case 3: put(i, 0x84); put(i, 0xC0u | bsrc << 3 | pick(8)); break;             /* test r8, r8 */
        case 4: put(i, 0xF6); put(i, 0xC0u | pick(8)); put(i, rimm()); break;         /* test r8, imm */
        case 5: put(i, 0xFE); put(i, 0xC0u | pick(2) << 3 | bdst); break;             /* inc / dec */
        case 6: put(i, 0xF6); put(i, 0xC0u | (2u + pick(2)) << 3 | bdst); break;      /* not / neg */
        case 7: put(i, 0x88); put(i, 0xC0u | bsrc << 3 | bdst); break;                /* mov r8, r8 */
        case 8: put(i, 0xB0u + bdst); put(i, rnd()); break;
        case 9: put(i, 0xD0); put(i, 0xC0u | (unsigned)k5[pick(5)] << 3 | bdst); break;   /* shift by 1 */
        case 10: put(i, 0x86); put(i, 0xC0u | (unsigned)bd[pick(6)] << 3 | bdst); break;  /* xchg */
        case 11: put(i, 0x0F); put(i, 0x90u + pick(16)); put(i, 0xC0u | bdst); break;     /* setcc */
        case 12: put(i, 0x0F); put(i, 0xB6u + 8u * pick(2)); put(i, 0xC0u | (unsigned)d << 3 | bsrc); break;
        case 13: put(i, pick(8) << 3 | 2); memop(i, bdst, hard); break;               /* alu r8, [m] */
        case 14: put(i, pick(8) << 3); memop(i, bsrc, hard); break;                   /* alu [m], r8 */
        case 15: put(i, 0x84); memop(i, bsrc, hard); break;                           /* test [m], r8 */
        case 16: put(i, 0x8A); memop(i, bdst, hard); break;                           /* mov r8, [m] */
        default: put(i, 0x88); memop(i, bsrc, hard); break;                           /* mov [m], r8 */
        }
        break;
    }
    case 37: case 38: {                                                               /* 16-bit */
        static const uint8_t k5[5] = { 0, 1, 4, 5, 7 };
        switch (pick(13)) {
        case 0: put(i, 0x66); put(i, pick(8) << 3 | 1); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;
        case 1: put(i, 0x66); put(i, 0x81); put(i, 0xC0u | pick(8) << 3 | (unsigned)d); put(i, rnd()); put(i, rnd()); break;
        case 2: put(i, 0x66); put(i, 0x83); put(i, 0xC0u | pick(8) << 3 | (unsigned)d); put(i, rimm()); break;
        case 3: put(i, 0x66); put(i, (pick(2) ? 0x40u : 0x48u) + (unsigned)d); break;
        case 4: put(i, 0x66); put(i, 0xF7); put(i, 0xC0u | (2u + pick(2)) << 3 | (unsigned)d); break;
        case 5: put(i, 0x66); put(i, 0xD1); put(i, 0xC0u | (unsigned)k5[pick(5)] << 3 | (unsigned)d); break;
        case 6: put(i, 0x0F); put(i, 0xB7u + 8u * pick(2)); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s); break;
        case 7: put(i, 0x66); put(i, 0x0F); put(i, 0xAF); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s);
                put(i, 0x66); put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d); break;
        case 8: put(i, 0x66); put(i, 0x89); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;
        case 9: put(i, 0x66); put(i, 0x87); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;
        case 10: put(i, 0x66); put(i, 0x0F); put(i, 0x40u + pick(16)); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s); break;
        case 11: put(i, 0x66); put(i, 0x85); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;
        default: if (pick(2)) put(i, 0x66);
                 put(i, 0x98u + pick(2)); break;                                      /* cbw cwde cwd cdq */
        }
        break;
    }
    case 39: case 40: case 41: {                                                      /* the rest */
        static const uint8_t k5[5] = { 0, 1, 4, 5, 7 };
        int hard = allow_fault && pick(8) == 0;
        switch (pick(24)) {
        case 15: put(i, 0x0F); put(i, 0xA3u + 8u * pick(4)); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;   /* bt.. r, r */
        case 16: put(i, 0x0F); put(i, 0xBA); put(i, 0xC0u | (4u + pick(4)) << 3 | (unsigned)d); put(i, rnd()); break; /* bt.. r, imm */
        case 17: put(i, 0x0F); put(i, 0xBA); memop(i, 4u + pick(4), hard); put(i, rnd()); break;                      /* bt.. [m], imm */
        case 22: case 23: {
            /* bt.. [m], r: the register counts bits from the operand, in
             * either direction and as far as 256 MiB */
            unsigned d8 = pick(120);
            int w16 = pick(8) == 0;
            /* inside the data page (ebx is DATA + 0x100), or at least 1 MiB
             * away, where nothing is mapped. The 16-bit form reaches 4 KiB
             * either way and stays inside the page. */
            uint32_t far = (1u << 23) + rnd() % ((1u << 31) - (1u << 23));
            int32_t lo = -(int32_t)((0x100 + d8) * 8), hi = (int32_t)((DATA_SIZE - 0x100 - d8 - 4) * 8);
            uint32_t off = !w16 && allow_fault && pick(6) == 0 ? (pick(2) ? far : 0u - far)
                         : (uint32_t)(lo + (int32_t)pick((unsigned)(hi - lo)));
            put(i, 0xB8u + (unsigned)d); put32(i, off);
            if (w16) put(i, 0x66);
            put(i, 0x0F); put(i, 0xA3u + 8u * pick(4));
            put(i, 0x43u | (unsigned)d << 3); put(i, d8);
            break;
        }
        case 18: put(i, 0x0F); put(i, 0xBCu + pick(2));                                                               /* bsf / bsr */
                 if (pick(3)) put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s); else memop(i, (unsigned)d, hard);
                 break;
        case 19: { unsigned o2 = pick(2) ? 0xA4u : 0xACu, cl = pick(2);                                               /* shld / shrd; then */
            put(i, 0x0F); put(i, o2 + cl);                                                                            /* OF may be undefined */
            if (pick(3)) put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); else memop(i, (unsigned)s, hard);
            if (!cl) put(i, pick(40));
            put(i, 0x85); put(i, 0xC0); break; }
        case 20: put(i, 0xD7); break;                                                 /* xlat */
        case 21: put(i, 0x0F); put(i, 0xAE); memop(i, 3, hard); break;                /* stmxcsr */
        case 0: put(i, 0x9F); put(i, 0x80); put(i, 0xE4); put(i, 0xEF); break;        /* lahf; and ah, ~AF */
        case 1: put(i, 0x9E); break;                                                  /* sahf */
        case 2: put(i, 0x87); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;  /* xchg r, r */
        case 3: put(i, 0x91u + pick(2)); break;                                       /* xchg eax, ecx / edx */
        case 4: put(i, 0x0F); put(i, 0xC8u + (unsigned)d); break;                     /* bswap */
        case 5: { unsigned k = k5[pick(5)];                                           /* shift by a count; then */
            put(i, 0xC1); put(i, 0xC0u | k << 3 | (unsigned)d); put(i, pick(40));     /* OF is undefined */
            put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d); break; }
        case 6: { unsigned k = k5[pick(5)];                                           /* shift by cl */
            put(i, 0xD3); put(i, 0xC0u | k << 3 | (unsigned)d);
            put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d); break; }
        case 7: put(i, 0xF7); put(i, 0xC0u | (4u + pick(2)) << 3 | (unsigned)s);      /* mul / imul */
                put(i, 0x85); put(i, 0xC0); break;
        case 8: switch (pick(3)) {
                case 0: put(i, 0x31); put(i, 0xD2); put(i, 0xF7); put(i, 0xF0u | (unsigned)s); break;     /* div */
                case 1: put(i, 0x99); put(i, 0xF7); put(i, 0xF8u | (unsigned)s); break;                   /* cdq; idiv */
                default: put(i, 0xC1); put(i, 0xFA); put(i, 30);                                          /* sar edx, 30: a 64-bit dividend */
                         put(i, 0xF7); put(i, 0xF8u | (unsigned)s); break;
                }
                break;
        case 9: put(i, 0x6B); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s); put(i, rimm());   /* imul r, r, imm */
                put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d); break;
        case 10: { unsigned k = k5[pick(5)];                                          /* shift [m] by cl */
            put(i, 0xD3); memop(i, k, hard);
            put(i, 0x85); put(i, 0xC0); break; }
        case 11: put(i, 0x81); memop(i, 7, hard); put32(i, rimm()); break;            /* cmp [m], imm */
        case 12: put(i, 0xF7); memop(i, 0, hard); put32(i, rimm()); break;            /* test [m], imm */
        case 13: put(i, 0xFCu + pick(2)); break;                                      /* cld / std */
        default: put(i, 0x0F); put(i, 0xAF); memop(i, (unsigned)d, hard);             /* imul r, [m] */
                 put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d); break;
        }
        break;
    }
    case 30: case 31: {                                                               /* read-modify-write */
        int hard = allow_fault && pick(6) == 0;
        switch (pick(7)) {
        case 0: put(i, pick(8) << 3 | 1); memop(i, (unsigned)s, hard); break;         /* alu [m], r */
        case 1: put(i, pick(8) << 3); memop(i, pick(3), hard); break;                 /* alu [m], al/cl/dl */
        case 2: put(i, 0x66); put(i, pick(8) << 3 | 1); memop(i, (unsigned)s, hard); break;   /* 16-bit */
        case 3: put(i, 0x83); memop(i, pick(8), hard); put(i, rimm()); break;         /* alu [m], imm8 */
        case 4: put(i, 0xFEu + pick(2)); memop(i, pick(2), hard); break;              /* inc / dec [m] */
        case 5: put(i, 0xF6u + pick(2)); memop(i, 2u + pick(2), hard); break;         /* not / neg [m] */
        default: { static const uint8_t k[5] = { 0, 1, 4, 5, 7 };                     /* shift [m], 1 */
            put(i, 0xD0u + pick(2)); memop(i, k[pick(5)], hard); break; }
        }
        break;
    }
    case 32: case 33: {                                                               /* loads and stores */
        int hard = allow_fault && pick(6) == 0;
        switch (pick(13)) {
        case 10: case 11: case 12: {
            /* movs cmps stos lods scas, one element or rep with a small
             * count, in whichever direction DF says. esi and edi point
             * into the data page, 64 bytes or more from its ends; a hard
             * one starts in its last bytes and runs over the end, or
             * starts where nothing is mapped. */
            static const uint8_t sop[5] = { 0xA4, 0xAA, 0xA6, 0xAC, 0xAE };
            unsigned k = pick(8), o = sop[k < 5 ? k : k & 1], rep = pick(3);
            uint32_t a1 = DATA + 64 + pick(DATA_SIZE - 128), a2 = DATA + 64 + pick(DATA_SIZE - 128);
            if (hard) { if (pick(2)) a2 = DATA + DATA_SIZE - 1 - pick(3); else a1 = pick(2) ? UNMAPPED : DATA + DATA_SIZE - 1 - pick(3); }
            put(i, 0xBE); put32(i, a1);                                               /* mov esi */
            put(i, 0xBF); put32(i, a2);                                               /* mov edi */
            if (rep) { put(i, 0xB9); put32(i, pick(6)); }                             /* mov ecx */
            if (pick(6) == 0) put(i, 0x66);
            if (rep) put(i, rep == 2 && (o == 0xA6 || o == 0xAE) ? 0xF2 : 0xF3);
            put(i, o + pick(2));
            break;
        }
        case 0: put(i, 0x89); memop(i, (unsigned)s, hard); break;                     /* mov [m], r */
        case 1: put(i, 0x66); put(i, 0x89); memop(i, (unsigned)s, hard); break;
        case 2: put(i, 0x88); memop(i, pick(3), hard); break;
        case 3: put(i, 0x8B); memop(i, (unsigned)d, hard); break;                     /* mov r, [m] */
        case 4: put(i, 0x0F); put(i, 0xB6u + pick(2) + 8u * pick(2)); memop(i, (unsigned)d, hard); break;  /* movzx / movsx */
        case 5: put(i, 0xC7); memop(i, 0, hard); put32(i, rimm()); break;             /* mov [m], imm */
        case 6: put(i, 0xFF); memop(i, 6, hard); put(i, 0x58u + (unsigned)d); break;  /* push [m]; pop r */
        case 7: put(i, 0x0F); put(i, 0x90u + pick(16)); memop(i, 0, hard); break;     /* setcc [m] */
        case 8: put(i, 0x0F); put(i, 0x40u + pick(16)); memop(i, (unsigned)d, hard); break;   /* cmovcc r, [m] */
        default: { static const uint8_t ops[6][2] = { { 0xD9, 3 }, { 0xDD, 3 }, { 0xD9, 0 }, { 0xDB, 3 }, { 0xDF, 0 }, { 0xD8, 2 } };
            unsigned k = pick(6);                     /* fstp m32/m64, fld m32, fistp m32, fild m16, fcom m32 */
            put(i, ops[k][0]); memop(i, ops[k][1], hard); break; }
        }
        break;
    }
    case 0: case 1: case 2:                       /* alu r, r */
        put(i, pick(8) << 3 | 1); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;
    case 3: case 4:                               /* alu r, imm8 / imm32 */
        if (pick(2)) { put(i, 0x83); put(i, 0xC0u | pick(8) << 3 | (unsigned)d); put(i, rimm()); }
        else { put(i, 0x81); put(i, 0xC0u | pick(8) << 3 | (unsigned)d); put32(i, rimm()); }
        break;
    case 5: put(i, 0x85); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;   /* test */
    case 6: put(i, (pick(2) ? 0x40u : 0x48u) + (unsigned)d); break;                  /* inc / dec */
    case 7: put(i, 0xF7); put(i, 0xC0u | (2u + pick(2)) << 3 | (unsigned)d); break;  /* not / neg */
    case 8: put(i, 0x89); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break;     /* mov r, r */
    case 9: put(i, 0xB8u + (unsigned)d); put32(i, rimm()); break;                    /* mov r, imm */
    case 10:                                                                          /* lea */
        put(i, 0x8D); put(i, 0x44u | (unsigned)d << 3);
        put(i, pick(4) << 6 | (unsigned)freg() << 3 | (unsigned)freg()); put(i, rnd());
        break;
    case 11: {                                                                        /* shift / rotate by 1 */
        static const uint8_t k[5] = { 0, 1, 4, 5, 7 };
        put(i, 0xD1); put(i, 0xC0u | (unsigned)k[pick(5)] << 3 | (unsigned)d);
        break;
    }
    case 12: put(i, 0x0F); put(i, 0x90u + pick(16)); put(i, 0xC0u | pick(3)); break; /* setcc al/cl/dl */
    case 13: put(i, 0x0F); put(i, 0x40u + pick(16)); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s); break;
    case 14: case 15: {                                                               /* memory */
        static const uint8_t ops[6] = { 0x8B, 0x89, 0x03, 0x01, 0x2B, 0x39 };
        put(i, ops[pick(6)]); put(i, 0x43u | (unsigned)d << 3); put(i, pick(120));
        break;
    }
    case 16: put(i, 0x9C); put(i, 0x58u + (unsigned)d);                               /* pushf; pop r */
             put(i, 0x81); put(i, 0xE0u | (unsigned)d); put32(i, ~0x10u);             /* and r, ~AF */
             put(i, 0x50u + (unsigned)d); put(i, 0x58u + (unsigned)d); break;         /* push r; pop r, so the
                                                    stack slot holds the masked value too */
    case 17: put(i, 0x50u + (unsigned)s); put(i, 0x58u + (unsigned)d); break;          /* push; pop */
    case 18: put(i, pick(2) ? 0xF8 : 0xF9); break;                                    /* clc / stc */
    case 19: put(i, 0xF5); break;                                                     /* cmc */
    case 20:
        if (allow_fault && pick(4) == 0) { put(i, 0x8B); put(i, 0x45u | (unsigned)d << 3); put(i, pick(64)); break; }
        put(i, 0x0F); put(i, 0xAF); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)s);   /* imul: then */
        put(i, 0x85); put(i, 0xC0u | (unsigned)d << 3 | (unsigned)d);                 /* test, as */
        break;                                                                        /* SF ZF PF are undefined */
    case 22: case 23: {                                                               /* x87 memory */
        static const uint8_t ops[8][2] = {
            { 0xD9, 0 }, { 0xDD, 0 },                 /* fld m32 / m64 */
            { 0xD8, 0 }, { 0xD8, 1 }, { 0xD8, 4 }, { 0xDC, 6 },   /* fadd fmul fsub m32, fdiv m64 */
            { 0xD9, 3 }, { 0xDD, 2 }                  /* fstp m32, fst m64 */
        };
        unsigned k = pick(8), base = 3;               /* [ebx+d8] */
        if (allow_fault && pick(8) == 0) base = 5;    /* [ebp+d8]: faults */
        put(i, ops[k][0]); put(i, 0x40u | (unsigned)ops[k][1] << 3 | base); put(i, pick(120));
        break;
    }
    case 24: case 25: {                                                               /* x87 registers */
        static const uint8_t ops[8] = { 0xC0, 0xC8, 0xE0, 0xF8 };   /* fadd fmul fsub fdivr st, st(i) */
        switch (pick(9)) {
        case 6: put(i, 0xD9); memop(i, 6, allow_fault && pick(4) == 0); break;        /* fnstenv */
        case 7: {                                                    /* fnstenv, fldenv of the same */
            unsigned d8 = pick(100);
            put(i, 0xD9); put(i, 0x73); put(i, d8);
            put(i, 0xD9); put(i, 0x63); put(i, d8);
            break;
        }
        case 8: put(i, 0xD9); memop(i, 4, allow_fault && pick(4) == 0); break;        /* fldenv of anything */
        case 0: put(i, 0xD8); put(i, ops[pick(4)] + pick(8)); break;
        case 1: put(i, 0xDE); put(i, 0xC1); break;                  /* faddp */
        case 2: put(i, 0xD9); put(i, 0xC8u + pick(8)); break;       /* fxch */
        case 3: put(i, 0xD9); put(i, 0xC0u + pick(8)); break;       /* fld st(i) */
        case 4: put(i, 0xDD); put(i, 0xD8u + pick(2)); break;       /* fstp st(0) / st(1) */
        default: { static const uint8_t c[5] = { 0xE8, 0xEE, 0xE0, 0xE1, 0xFA };   /* fld1 fldz fchs fabs fsqrt */
            put(i, 0xD9); put(i, c[pick(5)]); break; }
        }
        break;
    }
    case 26: put(i, pick(2) ? 0xDB : 0xDF); put(i, 0xF0u + pick(8)); break;           /* fcomi / fcomip */
    case 27: put(i, 0xDF); put(i, 0xE0); break;                                       /* fnstsw ax */
    case 28: put(i, 0xDA); put(i, 0xC0u + pick(4) * 8 + pick(8)); break;              /* fcmovcc */
    default: put(i, (pick(2) ? 0x11u : 0x19u)); put(i, 0xC0u | (unsigned)s << 3 | (unsigned)d); break; /* adc/sbb */
    }
}

typedef struct {
    b32_exit reason;
    uint32_t eip, regs[8], flags, fault;
    uint64_t count;
    uint8_t data[DATA_SIZE], rdonly[RDONLY_SIZE], smc[128], stack[256], fx[512], cross[64], top[256];
} state;

static uint32_t init_regs[8], init_flags;
static uint8_t init_data[DATA_SIZE], init_fx[512];

static void run(b32_cpu *cpu, b32_mem *mem, int jit, state *out)
{
    b32_exit_info info;
    b32_cpu_stats st0, st1;
    int r;
    b32_cpu_set_jit(cpu, jit);
    b32_cpu_flush_code(cpu);
    b32_mem_write(mem, DATA, init_data, DATA_SIZE);
    b32_mem_write(mem, RDONLY, init_data, RDONLY_SIZE);
    b32_mem_write(mem, CODE + 0x8000, init_data, 128);
    /* as far as the longest operand reaches from just before the boundary
     * (fnstenv: 28 bytes) */
    b32_mem_write(mem, CROSS + 0x1000 - 16, init_data + 256, 64);
    b32_mem_write(mem, TOP + TOP_SIZE - 256, init_data + 1024, 256);
    b32_mem_write(mem, STACK + STACK_SIZE - 512, init_data + 512, 512);
    for (r = 0; r < 8; r++) b32_cpu_set_reg(cpu, (b32_reg)r, init_regs[r]);
    b32_cpu_set_eflags(cpu, init_flags);
    b32_cpu_set_fxstate(cpu, init_fx);
    b32_cpu_set_eip(cpu, CODE);
    b32_cpu_get_stats(cpu, &st0);
    out->reason = b32_cpu_run(cpu, 100000, &info);
    b32_cpu_get_stats(cpu, &st1);
    out->count = st1.instructions - st0.instructions;
    out->eip = info.eip;
    out->fault = out->reason == B32_EXIT_PAGE_FAULT ? info.fault_addr : 0;
    for (r = 0; r < 8; r++) out->regs[r] = b32_cpu_get_reg(cpu, (b32_reg)r);
    out->flags = b32_cpu_get_eflags(cpu) & FLAGS_CMP;
    b32_mem_read(mem, DATA, out->data, DATA_SIZE);
    b32_mem_read(mem, RDONLY, out->rdonly, RDONLY_SIZE);
    b32_mem_read(mem, CODE + 0x8000, out->smc, sizeof out->smc);
    b32_mem_read(mem, STACK + STACK_SIZE - 256, out->stack, 256);
    b32_mem_read(mem, CROSS + 0x1000 - 16, out->cross, 64);
    b32_mem_read(mem, TOP + TOP_SIZE - 256, out->top, 256);
    b32_cpu_get_fxstate(cpu, out->fx);
}

static void dump(const uint8_t *code, int len)
{
    int k;
    for (k = 0; k < len; k++) printf("%02x", code[k]);
    printf("\n");
}

int main(int argc, char **argv)
{
    long n = 20000, p, failed = 0;
    int verbose = 0, a, have_jit;
    const char *one = NULL;           /* -x HEX: run this program (from a report) instead */
    b32_mem *mem;
    b32_cpu *cpu;
    static state s1, s2;
    static uint8_t pristine_fx[512];
    rng = 0x9E3779B97F4A7C15ull;
    for (a = 1; a < argc; a++) {
        if (!strcmp(argv[a], "-n") && a + 1 < argc) n = atol(argv[++a]);
        else if (!strcmp(argv[a], "-seed") && a + 1 < argc) rng ^= strtoull(argv[++a], NULL, 0) * 0x100000001B3ull;
        else if (!strcmp(argv[a], "-v")) verbose = 1;
        else if (!strcmp(argv[a], "-x") && a + 1 < argc) { one = argv[++a]; n = 1; verbose = 1; }
        else { fprintf(stderr, "usage: b32_jitdiff [-n PROGRAMS] [-seed S] [-v] [-x HEX]\n"); return 2; }
    }
    mem = b32_mem_create();
    if (!mem || b32_mem_map(mem, CODE, CODE_SIZE, B32_PROT_RWX) != B32_OK ||
        b32_mem_map(mem, DATA, DATA_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(mem, RDONLY, RDONLY_SIZE, B32_PROT_READ) != B32_OK ||
        b32_mem_map(mem, CROSS, CROSS_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(mem, TOP, TOP_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(mem, STACK, STACK_SIZE, B32_PROT_RW) != B32_OK) {
        fprintf(stderr, "cannot map guest memory\n");
        return 1;
    }
    cpu = b32_cpu_create(mem);
    have_jit = b32_cpu_set_jit(cpu, 1);
    b32_cpu_get_fxstate(cpu, pristine_fx);
    if (!have_jit) {
        printf("no JIT on this host: skipped\n");
        b32_cpu_destroy(cpu);
        b32_mem_destroy(mem);
        return 77;
    }

    for (p = 0; p < n; p++) {
        uint8_t code[4096] = { 0xDB, 0xE3 };                     /* fninit */
        int len = 2, count = 1 + (int)pick(40), k, r;
        for (k = 0; k < count; k++) {
            insn i;
            gen(&i, 1);
            if (pick(6) == 0) {
                /* jcc, or one of the loop family, over the next instruction */
                insn skip;
                gen(&skip, 0);
                code[len++] = (uint8_t)(pick(5) ? 0x70u + pick(16) : 0xE0u + pick(4));
                code[len++] = (uint8_t)skip.n;
                memcpy(code + len, skip.b, (size_t)skip.n);
                len += skip.n;
            } else if (pick(8) == 0) {
                /* calls, returns and jumps through registers and memory:
                 * each goes on at the instruction after it */
                insn t;
                unsigned rr = (unsigned)freg(), rp = (unsigned)freg(), d8 = pick(120);
                uint32_t at = CODE + (uint32_t)len;
                t.n = 0;
                switch (pick(8)) {
                case 0: put(&t, 0xE8); put32(&t, 0); put(&t, 0x58u + rp); break;                 /* call; pop */
                case 1: put(&t, 0x68); put32(&t, at + 6); put(&t, 0xC3); break;                  /* push; ret */
                case 2: put(&t, 0x50u + rp); put(&t, 0x68); put32(&t, at + 9);                   /* push; push; ret 4 */
                        put(&t, 0xC2); put(&t, 4); put(&t, 0); break;
                case 3: put(&t, 0xB8u + rr); put32(&t, at + 7); put(&t, 0xFF); put(&t, 0xE0u + rr); break;   /* jmp r */
                case 4: put(&t, 0xB8u + rr); put32(&t, at + 7); put(&t, 0xFF); put(&t, 0xD0u + rr);          /* call r; pop */
                        put(&t, 0x58u + rp); break;
                case 5: put(&t, 0xC7); put(&t, 0x43); put(&t, d8); put32(&t, at + 10);           /* jmp [m] */
                        put(&t, 0xFF); put(&t, 0x63); put(&t, d8); break;
                case 6: put(&t, 0xC7); put(&t, 0x43); put(&t, d8); put32(&t, at + 10);           /* call [m]; pop */
                        put(&t, 0xFF); put(&t, 0x53); put(&t, d8); put(&t, 0x58u + rp); break;
                default: put(&t, 0xEB); put(&t, 0); break;                                       /* jmp */
                }
                memcpy(code + len, t.b, (size_t)t.n);
                len += t.n;
            } else if (pick(10) == 0) {
                /* a short loop: mov ecx, 1..4; an instruction that leaves
                 * ecx alone; then loop / loope / loopne or dec ecx; jnz */
                static const int lr[4] = { EAX, EDX, ESI, EDI };
                insn t;
                unsigned ld = (unsigned)lr[pick(4)], ls = (unsigned)freg();
                t.n = 0;
                put(&t, 0xB9); put32(&t, 1 + pick(4));
                switch (pick(4)) {
                case 0: put(&t, pick(8) << 3 | 1); put(&t, 0xC0u | ls << 3 | ld); break;         /* alu r, r: 2 bytes */
                case 1: put(&t, 0x40u + ld); put(&t, 0x90); break;                               /* inc; nop */
                case 2: put(&t, 0x01); put(&t, 0x43u | ld << 3); put(&t, pick(120)); break;      /* add [ebx+d8], r */
                default: put(&t, 0xD1); put(&t, 0xC0u | ld); break;                              /* rol r, 1 */
                }
                if (pick(3)) { put(&t, 0xE0u + pick(3)); put(&t, (unsigned)(5 - t.n - 1)); }     /* back to the instruction */
                else { put(&t, 0x49); put(&t, 0x75); put(&t, (unsigned)(5 - t.n - 1)); }
                memcpy(code + len, t.b, (size_t)t.n);
                len += t.n;
            }
            memcpy(code + len, i.b, (size_t)i.n);
            len += i.n;
        }
        code[len++] = 0xF4;                                       /* hlt */
        if (one) {
            for (len = 0; one[2 * len] && one[2 * len + 1] && len < (int)sizeof code; len++) {
                unsigned v;
                if (sscanf(one + 2 * len, "%2x", &v) != 1) break;
                code[len] = (uint8_t)v;
            }
        }
        b32_mem_write(mem, CODE, code, (size_t)len);

        for (r = 0; r < 8; r++) init_regs[r] = rimm();
        init_regs[EBX] = DATA + 0x100;
        init_regs[ESP] = STACK + STACK_SIZE - 64;
        init_regs[EBP] = UNMAPPED;
        init_flags = 0x2u | (rnd() & (FLAGS_CMP & ~0x0400u));
        for (k = 0; k < DATA_SIZE; k++) init_data[k] = (uint8_t)rnd();
        {
            /* floats and doubles the SSE instructions can do something
             * with, next to the random bits; then the xmm registers and
             * an MXCSR with some rounding mode, DAZ and FTZ and (rarely)
             * an unmasked exception */
            static const float fv[8] = { 0.0f, 1.0f, -2.5f, 3.0e10f, 1.0e-40f, -7.0f, 100.25f, 0.1f };
            static const double dv[8] = { 0.0, 1.0, -2.5, 3.0e200, 1.0e-310, -7.0, 100.25, 0.1 };
            uint32_t mx = 0x1F80u | pick(4) << 13 | pick(2) << 6 | pick(2) << 15;
            if (pick(16) == 0) mx &= ~(0x80u << pick(6));
            for (k = 0; k < 8; k++) {
                if (pick(2)) memcpy(init_data + 0x100 + 4 * k, &fv[pick(8)], 4);
                if (pick(2)) memcpy(init_data + 0x140 + 8 * k, &dv[pick(8)], 8);
            }
            memcpy(init_fx, pristine_fx, 512);
            for (k = 0; k < 128; k++) init_fx[160 + k] = (uint8_t)rnd();
            for (k = 0; k < 8; k++) {
                if (pick(2)) memcpy(init_fx + 160 + 16 * k + 4 * pick(4), &fv[pick(8)], 4);
                if (pick(2)) memcpy(init_fx + 160 + 16 * k + 8 * pick(2), &dv[pick(8)], 8);
            }
            memcpy(init_fx + 24, &mx, 4);
            /* the x87 registers, which are the mm registers: fninit leaves them */
            for (k = 0; k < 8; k++) {
                int b;
                if (pick(4) == 0) continue;
                for (b = 0; b < 10; b++) init_fx[32 + 16 * k + b] = (uint8_t)rnd();
            }
        }

        run(cpu, mem, 0, &s1);
        run(cpu, mem, 1, &s2);
        if (s1.reason != s2.reason || s1.eip != s2.eip || s1.fault != s2.fault || s1.count != s2.count ||
            memcmp(s1.regs, s2.regs, sizeof s1.regs) || s1.flags != s2.flags ||
            memcmp(s1.data, s2.data, sizeof s1.data) || memcmp(s1.rdonly, s2.rdonly, sizeof s1.rdonly) ||
            memcmp(s1.smc, s2.smc, sizeof s1.smc) || memcmp(s1.stack, s2.stack, sizeof s1.stack) ||
            memcmp(s1.cross, s2.cross, sizeof s1.cross) ||
            memcmp(s1.top, s2.top, sizeof s1.top) ||
            memcmp(s1.fx, s2.fx, sizeof s1.fx)) {
            failed++;
            if (failed <= 5 || verbose) {
                printf("program %ld differs: exit %d/%d eip %08x/%08x flags %03x/%03x count %lu/%lu\n", p,
                       (int)s1.reason, (int)s2.reason, s1.eip, s2.eip, s1.flags, s2.flags,
                       (unsigned long)s1.count, (unsigned long)s2.count);
                for (r = 0; r < 8; r++)
                    if (s1.regs[r] != s2.regs[r]) printf("  r%d: %08x / %08x\n", r, s1.regs[r], s2.regs[r]);
                if (memcmp(s1.data, s2.data, sizeof s1.data)) printf("  data differs\n");
                if (memcmp(s1.rdonly, s2.rdonly, sizeof s1.rdonly)) printf("  the read-only page differs\n");
                if (memcmp(s1.smc, s2.smc, sizeof s1.smc)) printf("  the code page differs\n");
                if (memcmp(s1.stack, s2.stack, sizeof s1.stack)) printf("  stack differs\n");
                for (r = 0; r < 512; r++)
                    if (s1.fx[r] != s2.fx[r]) {
                        printf("  x87/SSE state differs from byte %d: fsw %04x / %04x, ftw %02x / %02x\n", r,
                               s1.fx[2] | s1.fx[3] << 8, s2.fx[2] | s2.fx[3] << 8, s1.fx[4], s2.fx[4]);
                        break;
                    }
                printf("  code: ");
                dump(code, len);
            }
        }
    }
    printf("%ld programs, %ld differ\n", n, failed);
    b32_cpu_destroy(cpu);
    b32_mem_destroy(mem);
    return failed ? 1 : 0;
}
