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
 * host and the fip/fop stores it defers) and sometimes an access that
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

typedef struct { uint8_t b[16]; int n; } insn;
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

/* One instruction. allow_fault: it may be the faulting load. */
static void gen(insn *i, int allow_fault)
{
    int d = freg(), s = freg();
    i->n = 0;
    switch (pick(42)) {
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
        switch (pick(15)) {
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
        case 8: if (pick(2)) { put(i, 0x31); put(i, 0xD2); put(i, 0xF7); put(i, 0xF0u | (unsigned)s); }   /* div */
                else { put(i, 0x99); put(i, 0xF7); put(i, 0xF8u | (unsigned)s); }                         /* idiv */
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
        switch (pick(10)) {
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
        switch (pick(6)) {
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
    uint8_t data[DATA_SIZE], rdonly[RDONLY_SIZE], smc[128], stack[256], fx[512], cross[16];
} state;

static uint32_t init_regs[8], init_flags;
static uint8_t init_data[DATA_SIZE];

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
    b32_mem_write(mem, CROSS + 0x1000 - 8, init_data + 256, 16);
    b32_mem_write(mem, STACK + STACK_SIZE - 512, init_data + 512, 512);
    for (r = 0; r < 8; r++) b32_cpu_set_reg(cpu, (b32_reg)r, init_regs[r]);
    b32_cpu_set_eflags(cpu, init_flags);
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
    b32_mem_read(mem, CROSS + 0x1000 - 8, out->cross, 16);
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
        b32_mem_map(mem, STACK, STACK_SIZE, B32_PROT_RW) != B32_OK) {
        fprintf(stderr, "cannot map guest memory\n");
        return 1;
    }
    cpu = b32_cpu_create(mem);
    have_jit = b32_cpu_set_jit(cpu, 1);
    if (!have_jit) {
        printf("no JIT on this host: skipped\n");
        b32_cpu_destroy(cpu);
        b32_mem_destroy(mem);
        return 77;
    }

    for (p = 0; p < n; p++) {
        uint8_t code[1024] = { 0xDB, 0xE3 };                     /* fninit */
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

        run(cpu, mem, 0, &s1);
        run(cpu, mem, 1, &s2);
        if (s1.reason != s2.reason || s1.eip != s2.eip || s1.fault != s2.fault || s1.count != s2.count ||
            memcmp(s1.regs, s2.regs, sizeof s1.regs) || s1.flags != s2.flags ||
            memcmp(s1.data, s2.data, sizeof s1.data) || memcmp(s1.rdonly, s2.rdonly, sizeof s1.rdonly) ||
            memcmp(s1.smc, s2.smc, sizeof s1.smc) || memcmp(s1.stack, s2.stack, sizeof s1.stack) ||
            memcmp(s1.cross, s2.cross, sizeof s1.cross) ||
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
