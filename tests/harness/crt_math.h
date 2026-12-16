/*
 * Host-side reference code of the tests, on a MinGW host.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * On a MinGW host bridge32 gives guests the Windows C runtime's math
 * functions, not the x87 versions of the compiler's own library (see
 * src/win32/msvcrt_math.c). Code that computes the expected results of a
 * test natively is compiled with this header (-include), so that it calls
 * the same functions and the two sides agree to the last bit.
 */
#ifndef B32_TEST_CRT_MATH_H
#define B32_TEST_CRT_MATH_H
#if defined(__MINGW32__) && defined(__x86_64__)
#include <math.h>
extern double (*__imp_sin)(double);
extern double (*__imp_cos)(double);
extern double (*__imp_tan)(double);
extern double (*__imp_asin)(double);
extern double (*__imp_acos)(double);
extern double (*__imp_atan)(double);
extern double (*__imp_sinh)(double);
extern double (*__imp_cosh)(double);
extern double (*__imp_tanh)(double);
extern double (*__imp_exp)(double);
extern double (*__imp_log)(double);
extern double (*__imp_log10)(double);
extern double (*__imp_atan2)(double, double);
extern double (*__imp_pow)(double, double);
#define sin (*__imp_sin)
#define cos (*__imp_cos)
#define tan (*__imp_tan)
#define asin (*__imp_asin)
#define acos (*__imp_acos)
#define atan (*__imp_atan)
#define sinh (*__imp_sinh)
#define cosh (*__imp_cosh)
#define tanh (*__imp_tanh)
#define exp (*__imp_exp)
#define log (*__imp_log)
#define log10 (*__imp_log10)
#define atan2 (*__imp_atan2)
#define pow (*__imp_pow)
#endif
#endif /* B32_TEST_CRT_MATH_H */
