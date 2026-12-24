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
extern f64 (*__imp_sin)(f64);
extern f64 (*__imp_cos)(f64);
extern f64 (*__imp_tan)(f64);
extern f64 (*__imp_asin)(f64);
extern f64 (*__imp_acos)(f64);
extern f64 (*__imp_atan)(f64);
extern f64 (*__imp_sinh)(f64);
extern f64 (*__imp_cosh)(f64);
extern f64 (*__imp_tanh)(f64);
extern f64 (*__imp_exp)(f64);
extern f64 (*__imp_log)(f64);
extern f64 (*__imp_log10)(f64);
extern f64 (*__imp_atan2)(f64, f64);
extern f64 (*__imp_pow)(f64, f64);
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
