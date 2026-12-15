/*
 * Software 80-bit extended precision arithmetic for the x87 (and the
 * rounding core the SSE code shares).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the IEEE 754 standard and the x87 chapter of the Intel SDM,
 * volume 1. Values are kept in the x87 register format: a 64-bit
 * significand with an explicit integer bit, and a 15-bit exponent with the
 * sign above it.
 */
#ifndef B32_F80_H
#define B32_F80_H

#include <stdint.h>

typedef struct { uint64_t m; uint16_t se; } b32_f80;

/* Exception flags, in x87 status word / MXCSR bit order. */
enum {
    F80_IE = 0x01, F80_DE = 0x02, F80_ZE = 0x04, F80_OE = 0x08, F80_UE = 0x10, F80_PE = 0x20,
    F80_C1 = 0x200,  /* the result was rounded up (x87 C1) */
    F80_TINY = 0x400, /* the rounded result was tiny (SSE flush-to-zero) */
    F80_WIDE_PE = 0x800 /* tiny or overflowing, and inexact at full precision
                           with an unbounded exponent (what an unmasked SSE
                           underflow or overflow reports as PE) */
};

/* Rounding control, as in the x87 control word and MXCSR. */
enum { F80_RN = 0, F80_RD = 1, F80_RU = 2, F80_RZ = 3 };

typedef struct {
    unsigned rc;     /* F80_RN .. F80_RZ                          */
    unsigned pc;     /* significand bits for + - * / sqrt: 24, 53 or 64 */
    unsigned exc;    /* flags raised (ORed in)                    */
    unsigned fmt;    /* 0: x87 registers (pc bits, extended range);
                        F80_FMT_SGL / F80_FMT_DBL: IEEE single or double
                        range and precision (SSE), pc ignored */
} f80_env;

enum { F80_FMT_EXT = 0, F80_FMT_SGL = 1, F80_FMT_DBL = 2 };

/* Operand classes. */
enum { F80_ZERO, F80_NORMAL, F80_DENORMAL, F80_INF, F80_QNAN, F80_SNAN, F80_UNSUPPORTED };
int f80_class(b32_f80 a);

#define F80_SIGN(a) (((a).se >> 15) & 1)
#define F80_EXP(a)  ((a).se & 0x7FFF)

extern const b32_f80 f80_indefinite;      /* default NaN: -QNaN, 0xC000... */

b32_f80 f80_make(int sign, int32_t exp, uint64_t m);

/* Arithmetic, rounded to env->pc bits with env->rc. */
b32_f80 f80_add(f80_env *e, b32_f80 a, b32_f80 b);
b32_f80 f80_sub(f80_env *e, b32_f80 a, b32_f80 b);
b32_f80 f80_mul(f80_env *e, b32_f80 a, b32_f80 b);
b32_f80 f80_div(f80_env *e, b32_f80 a, b32_f80 b);
b32_f80 f80_sqrt(f80_env *e, b32_f80 a);

/* Rounds to an integral value with env->rc (frndint). */
b32_f80 f80_round_int(f80_env *e, b32_f80 a);

/* fscale, fxtract, fprem / fprem1 (quotient's low 3 bits in *q, *partial
 * set when the reduction is incomplete). */
b32_f80 f80_scale(f80_env *e, b32_f80 a, b32_f80 b);
void    f80_extract(f80_env *e, b32_f80 a, b32_f80 *exp_out, b32_f80 *sig_out);
b32_f80 f80_rem(f80_env *e, b32_f80 a, b32_f80 b, int ieee, unsigned *q, int *partial);

/* Comparison: -1 less, 0 equal, 1 greater, 2 unordered. `quiet` raises IE
 * only for signalling NaNs (fucom), otherwise for any NaN (fcom). */
int f80_compare(f80_env *e, b32_f80 a, b32_f80 b, int quiet);

/* Conversions. Loads are exact (they may still raise IE/DE). */
b32_f80  f80_from_i64(int64_t v);
b32_f80  f80_from_f32(f80_env *e, uint32_t bits);
b32_f80  f80_from_f64(f80_env *e, uint64_t bits);
uint32_t f80_to_f32(f80_env *e, b32_f80 a);
uint64_t f80_to_f64(f80_env *e, b32_f80 a);
/* To a signed integer of `bits` (16, 32, 64), rounding with env->rc, or
 * truncating when trunc is set. Out of range or NaN: IE and the integer
 * indefinite (the most negative value). */
int64_t  f80_to_int(f80_env *e, b32_f80 a, unsigned bits, int trunc);
b32_f80  f80_from_bcd(const uint8_t bcd[10]);
void     f80_to_bcd(f80_env *e, b32_f80 a, uint8_t bcd[10]);

/* Host double conversions for the transcendental functions (round to
 * nearest; lose precision below 53 bits). */
double  f80_to_double(b32_f80 a);
b32_f80 f80_from_double(f80_env *e, double d);

/* Quiets a NaN; checks operands of a binary operation for NaNs and
 * returns 1 with the x87 propagated result in *out if there was one. */
int f80_nan2(f80_env *e, b32_f80 a, b32_f80 b, b32_f80 *out);
int f80_nan1(f80_env *e, b32_f80 a, b32_f80 *out);

#endif
