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
    UNMAPPED = 0x50000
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
    switch (pick(4)) {
    case 0: put32(i, RDONLY + pick(200)); break;                   /* stores fault */
    case 1: put32(i, DATA + DATA_SIZE - 1 - pick(3)); break;       /* runs into an unmapped page */
    case 2: put32(i, CODE + 0x8000 + pick(64)); break;             /* the code page */
    default: put32(i, UNMAPPED + pick(64)); break;
    }
}

/* One instruction. allow_fault: it may be the faulting load. */
static void gen(insn *i, int allow_fault)
{
    int d = freg(), s = freg();
    i->n = 0;
    switch (pick(34)) {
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
    uint8_t data[DATA_SIZE], rdonly[RDONLY_SIZE], smc[128], stack[256], fx[512];
} state;

static uint32_t init_regs[8], init_flags;
static uint8_t init_data[DATA_SIZE];

static void run(b32_cpu *cpu, b32_mem *mem, int jit, state *out)
{
    b32_exit_info info;
    int r;
    b32_cpu_set_jit(cpu, jit);
    b32_cpu_flush_code(cpu);
    b32_mem_write(mem, DATA, init_data, DATA_SIZE);
    b32_mem_write(mem, RDONLY, init_data, RDONLY_SIZE);
    b32_mem_write(mem, CODE + 0x8000, init_data, 128);
    for (r = 0; r < 8; r++) b32_cpu_set_reg(cpu, (b32_reg)r, init_regs[r]);
    b32_cpu_set_eflags(cpu, init_flags);
    b32_cpu_set_eip(cpu, CODE);
    out->reason = b32_cpu_run(cpu, 100000, &info);
    out->eip = info.eip;
    out->fault = out->reason == B32_EXIT_PAGE_FAULT ? info.fault_addr : 0;
    for (r = 0; r < 8; r++) out->regs[r] = b32_cpu_get_reg(cpu, (b32_reg)r);
    out->flags = b32_cpu_get_eflags(cpu) & FLAGS_CMP;
    b32_mem_read(mem, DATA, out->data, DATA_SIZE);
    b32_mem_read(mem, RDONLY, out->rdonly, RDONLY_SIZE);
    b32_mem_read(mem, CODE + 0x8000, out->smc, sizeof out->smc);
    b32_mem_read(mem, STACK + STACK_SIZE - 256, out->stack, 256);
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
                /* jcc over the next instruction */
                insn skip;
                gen(&skip, 0);
                code[len++] = (uint8_t)(0x70u + pick(16));
                code[len++] = (uint8_t)skip.n;
                memcpy(code + len, skip.b, (size_t)skip.n);
                len += skip.n;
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
        if (s1.reason != s2.reason || s1.eip != s2.eip || s1.fault != s2.fault ||
            memcmp(s1.regs, s2.regs, sizeof s1.regs) || s1.flags != s2.flags ||
            memcmp(s1.data, s2.data, sizeof s1.data) || memcmp(s1.rdonly, s2.rdonly, sizeof s1.rdonly) ||
            memcmp(s1.smc, s2.smc, sizeof s1.smc) || memcmp(s1.stack, s2.stack, sizeof s1.stack) ||
            memcmp(s1.fx, s2.fx, sizeof s1.fx)) {
            failed++;
            if (failed <= 5 || verbose) {
                printf("program %ld differs: exit %d/%d eip %08x/%08x flags %03x/%03x\n", p,
                       (int)s1.reason, (int)s2.reason, s1.eip, s2.eip, s1.flags, s2.flags);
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
