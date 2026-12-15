/*
 * Checks the software 80-bit arithmetic (src/cpu/f80.c) against the host's
 * own x87 unit: random operands, every rounding mode and precision, and
 * the result bits, the exception flags and the condition codes compared.
 * Only built for x86 hosts with GCC or Clang (it uses inline assembly).
 *
 * Usage: b32_f80test [-n CASES-PER-OP] [-seed N] [-v]
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "cpu/f80.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { uint64_t m; uint16_t se; uint16_t pad[3]; } x80;   /* 16-byte slot */

static uint64_t rng;
static uint64_t rnd(void)
{
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return rng;
}

/* A random operand that hits the interesting cases often. */
static b32_f80 operand(void)
{
    b32_f80 v;
    unsigned k = (unsigned)(rnd() % 100);
    int sign = (int)(rnd() & 1);
    uint64_t m = rnd() | 0x8000000000000000ull;
    int32_t e;
    switch (rnd() % 6) {          /* significand shapes */
    case 0: m = 0x8000000000000000ull | (rnd() & 0xFF); break;
    case 1: m = ~0ull << (rnd() % 64); break;
    case 2: m = 0x8000000000000000ull | (rnd() << 40); break;
    default: break;
    }
    if (k < 60) e = 0x3FFF + (int32_t)(rnd() % 140) - 70;
    else if (k < 70) e = (int32_t)(rnd() % 0x7FFF);
    else if (k < 76) e = 1 + (int32_t)(rnd() % 80);
    else if (k < 82) e = 0x7FFE - (int32_t)(rnd() % 80);
    else if (k < 88) { e = 0; m >>= 1 + rnd() % 63; }           /* denormal */
    else if (k < 91) { e = 0; m = 0; }                           /* zero */
    else if (k < 94) { e = 0x7FFF; m = 0x8000000000000000ull; }  /* infinity */
    else if (k < 98) { e = 0x7FFF; if (!(m << 1)) m |= 1; }      /* NaN */
    else if (k < 99) { e = 1 + (int32_t)(rnd() % 0x7FFE); m &= ~0x8000000000000000ull; } /* unnormal */
    else { e = 0; m |= 0x8000000000000000ull; }                  /* pseudo-denormal */
    v.m = m;
    v.se = (uint16_t)((sign << 15) | (e & 0x7FFF));
    return v;
}

enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_SQRT, OP_RNDINT, OP_SCALE, OP_PREM, OP_PREM1,
       OP_COM, OP_UCOM, OP_ST32, OP_ST64, OP_IST16, OP_IST32, OP_IST64, OP_LD32, OP_LD64,
       OP_XTRACT, OP_COUNT };
static const char *names[OP_COUNT] = {
    "fadd", "fsub", "fmul", "fdiv", "fsqrt", "frndint", "fscale", "fprem", "fprem1",
    "fcom", "fucom", "fst m32", "fst m64", "fist m16", "fist m32", "fist m64", "fld m32", "fld m64",
    "fxtract"
};

/* Runs one operation on the hardware: st0 = a, st1 = b. */
static void hw(int op, b32_f80 a, b32_f80 b, uint16_t cw, x80 *r, x80 *r2, uint64_t *mem, uint16_t *sw)
{
    x80 xa, xb;
    uint16_t s = 0;
    memset(&xa, 0, sizeof xa); memset(&xb, 0, sizeof xb);
    xa.m = a.m; xa.se = a.se; xb.m = b.m; xb.se = b.se;
    memset(r, 0, sizeof *r); memset(r2, 0, sizeof *r2);
#define PRE  "fninit\n fldcw %[cw]\n fldt %[b]\n fldt %[a]\n"
#define POST "fnstsw %[sw]\n fstpt %[r]\n fstpt %[r2]\n fninit\n"
#define RUN(body) __asm__ volatile(PRE body POST \
        : [r] "=m"(*r), [r2] "=m"(*r2), [sw] "=m"(s), [mem] "+m"(*mem) \
        : [a] "m"(xa), [b] "m"(xb), [cw] "m"(cw) : "memory")
    switch (op) {
    case OP_ADD:    RUN(".byte 0xD8, 0xC1\n"); break;   /* fadd st0, st1 */
    case OP_SUB:    RUN(".byte 0xD8, 0xE1\n"); break;   /* fsub st0, st1 */
    case OP_MUL:    RUN(".byte 0xD8, 0xC9\n"); break;
    case OP_DIV:    RUN(".byte 0xD8, 0xF1\n"); break;
    case OP_SQRT:   RUN("fsqrt\n"); break;
    case OP_RNDINT: RUN("frndint\n"); break;
    case OP_SCALE:  RUN("fscale\n"); break;
    case OP_PREM:   RUN("fprem\n"); break;
    case OP_PREM1:  RUN("fprem1\n"); break;
    case OP_COM:    RUN(".byte 0xD8, 0xD1\n"); break;   /* fcom st1 */
    case OP_UCOM:   RUN(".byte 0xDD, 0xE1\n"); break;   /* fucom st1 */
    case OP_ST32:   RUN("fsts %[mem]\n"); break;
    case OP_ST64:   RUN("fstl %[mem]\n"); break;
    case OP_IST16:  RUN("fists %[mem]\n"); break;
    case OP_IST32:  RUN("fistl %[mem]\n"); break;
    case OP_IST64:  RUN("fld %%st(0)\n fistpll %[mem]\n"); break;
    case OP_LD32:   RUN("fstp %%st(0)\n flds %[mem]\n"); break;
    case OP_LD64:   RUN("fstp %%st(0)\n fldl %[mem]\n"); break;
    default:        RUN("fstp %%st(1)\n fxtract\n"); break;   /* st0 = sig, st1 = exp */
    }
    *sw = s;
}

static int emu(int op, b32_f80 a, b32_f80 b, uint16_t cw, b32_f80 *r, b32_f80 *r2, uint64_t *mem, uint16_t *sw)
{
    f80_env e;
    unsigned q = 0, cc = 0;
    int partial = 0, rel;
    static const unsigned pcs[4] = { 24, 64, 53, 64 };
    e.rc = (cw >> 10) & 3;
    e.pc = pcs[(cw >> 8) & 3];
    e.exc = 0;
    e.fmt = 0;
    *r = a; *r2 = b;
    switch (op) {
    case OP_ADD: *r = f80_add(&e, a, b); break;
    case OP_SUB: *r = f80_sub(&e, a, b); break;
    case OP_MUL: *r = f80_mul(&e, a, b); break;
    case OP_DIV: *r = f80_div(&e, a, b); break;
    case OP_SQRT: *r = f80_sqrt(&e, a); break;
    case OP_RNDINT: *r = f80_round_int(&e, a); break;
    case OP_SCALE: *r = f80_scale(&e, a, b); break;
    case OP_PREM: case OP_PREM1:
        *r = f80_rem(&e, a, b, op == OP_PREM1, &q, &partial);
        if (partial) cc = 0x0400;
        else cc = ((q & 4) ? 0x0100 : 0) | ((q & 2) ? 0x4000 : 0) | ((q & 1) ? 0x0200 : 0);
        e.exc &= ~(unsigned)F80_C1;
        break;
    case OP_COM: case OP_UCOM:
        rel = f80_compare(&e, a, b, op == OP_UCOM);
        cc = rel < 0 ? 0x0100 : rel == 0 ? 0x4000 : rel == 1 ? 0 : 0x4500;
        break;
    case OP_ST32: *mem = f80_to_f32(&e, a); break;
    case OP_ST64: *mem = f80_to_f64(&e, a); break;
    case OP_IST16: *mem = (uint16_t)f80_to_int(&e, a, 16, 0); break;
    case OP_IST32: *mem = (uint32_t)f80_to_int(&e, a, 32, 0); break;
    case OP_IST64: *mem = (uint64_t)f80_to_int(&e, a, 64, 0); break;
    case OP_LD32: *r = f80_from_f32(&e, (uint32_t)*mem); break;
    case OP_LD64: *r = f80_from_f64(&e, *mem); break;
    default: f80_extract(&e, a, r2, r); break;
    }
    *sw = (uint16_t)((e.exc & 0x3F) | ((e.exc & F80_C1) ? 0x0200 : 0) | cc);
    return partial;
}

int main(int argc, char **argv)
{
    long per = 200000, i, fails = 0, shown = 0;
    int op, verbose = 0;
    rng = 0x2545F4914F6CDD1Dull;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-n") && i + 1 < argc) per = atol(argv[++i]);
        else if (!strcmp(argv[i], "-seed") && i + 1 < argc) rng = strtoull(argv[++i], NULL, 0) | 1;
        else if (!strcmp(argv[i], "-v")) verbose = 1;
    }
    for (op = 0; op < OP_COUNT; op++) {
        long bad = 0;
        for (i = 0; i < per; i++) {
            b32_f80 a = operand(), b = operand(), er, er2;
            uint16_t cw = (uint16_t)(0x037F & ~0x0F00) | (uint16_t)((rnd() & 0xF) << 8), hsw, esw, mask;
            uint64_t hmem, emem;
            x80 hr, hr2;
            int partial, ok;
            if ((cw & 0x0300) == 0x0100) cw |= 0x0200;   /* reserved precision: skip */
            if (op == OP_LD32) { hmem = (uint32_t)rnd(); if (rnd() & 1) hmem &= 0x807FFFFFu; }
            else if (op == OP_LD64) { hmem = rnd(); if (rnd() & 1) hmem &= 0x800FFFFFFFFFFFFFull; }
            else hmem = 0;
            emem = hmem;
            if (op == OP_PREM || op == OP_PREM1) {
                /* keep the exponent difference small enough for a complete
                 * remainder: the partial step's size is implementation-defined */
                if ((rnd() & 3) && (a.se & 0x7FFF) != 0x7FFF && (b.se & 0x7FFF) != 0x7FFF && (a.se & 0x7FFF) && (b.se & 0x7FFF))
                    b.se = (uint16_t)((b.se & 0x8000) | ((a.se & 0x7FFF) - (int)(rnd() % 66) + 2));
            }
            {
                uint64_t m2 = hmem;
                hw(op, a, b, cw, &hr, &hr2, &m2, &hsw);
                hmem = (op == OP_LD32 || op == OP_LD64) ? emem : m2;
            }
            partial = emu(op, a, b, cw, &er, &er2, &emem, &esw);
            mask = 0x003F | 0x0200;
            if (op == OP_PREM || op == OP_PREM1 || op == OP_COM || op == OP_UCOM) mask |= 0x4500;
            if ((op == OP_PREM || op == OP_PREM1) && partial) mask = 0x003F | 0x0400;
            if (op == OP_COM || op == OP_UCOM) mask &= ~0x0200;
            ok = (hsw & mask) == (esw & mask);
            if (op == OP_COM || op == OP_UCOM) { /* no result */ }
            else if (op >= OP_ST32 && op <= OP_IST64) ok = ok && hmem == emem;
            else if (op == OP_XTRACT) ok = ok && hr.m == er.m && hr.se == er.se && hr2.m == er2.m && hr2.se == er2.se;
            else if ((op == OP_PREM || op == OP_PREM1) && partial) { /* value depends on the CPU's step */ }
            else ok = ok && hr.m == er.m && hr.se == er.se;
            if (!ok) {
                bad++;
                if (shown < 40 || verbose) {
                    shown++;
                    printf("%-8s cw %04x a %04x:%016llx b %04x:%016llx\n  hw  %04x:%016llx mem %016llx sw %04x\n  emu %04x:%016llx mem %016llx sw %04x\n",
                           names[op], cw, a.se, (unsigned long long)a.m, b.se, (unsigned long long)b.m,
                           hr.se, (unsigned long long)hr.m, (unsigned long long)hmem, hsw & mask,
                           er.se, (unsigned long long)er.m, (unsigned long long)emem, esw & mask);
                }
            }
        }
        printf("%-8s %ld cases, %ld mismatches\n", names[op], per, bad);
        fails += bad;
    }
    printf("%ld mismatches in total\n", fails);
    return fails ? 1 : 0;
}
