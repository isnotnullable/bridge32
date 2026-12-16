/*
 * The 1.0 release-candidate suite: each library is built from its own,
 * unmodified sources into a 32-bit DLL together with one small driver
 * file from this directory. Every driver DLL exports the same entry
 * points, so one host program runs all of them through bridge32
 * (tests/realworld/rctest.c) and one 32-bit Windows program loads the
 * very same DLL files natively (tests/realworld/rc_native32.c):
 *
 *   void        rc_input(const void *data, int size)   optional; input file
 *   int         rc_test(char *out, int cap)            the correctness transcript
 *   int         rc_bench_count(void)
 *   const char *rc_bench_name(int i)
 *   unsigned    rc_bench(int i, int quick)             one timed workload; a checksum
 *
 * rc_test writes a text transcript of everything it checked and returns
 * its length (negative on failure). The two runs, emulated and native,
 * must give the same transcript byte for byte.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef RC_H
#define RC_H

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __cplusplus
#  define RC_EXTERN extern "C"
#else
#  define RC_EXTERN
#endif
#define RC_EXPORT RC_EXTERN __declspec(dllexport)
#define RC_CALL __cdecl

RC_EXPORT int RC_CALL rc_test(char *out, int cap);
RC_EXPORT int RC_CALL rc_bench_count(void);
RC_EXPORT const char *RC_CALL rc_bench_name(int i);
RC_EXPORT unsigned RC_CALL rc_bench(int i, int quick);

/* The transcript: text appended to the caller's buffer. */
typedef struct { char *p; int n, cap, overflow; } rc_out;

static void rc_printf(rc_out *o, const char *fmt, ...)
{
    va_list ap;
    int k;
    if (o->overflow) return;
    va_start(ap, fmt);
    k = vsnprintf(o->p + o->n, (size_t)(o->cap - o->n), fmt, ap);
    va_end(ap);
    if (k < 0 || k >= o->cap - o->n) { o->overflow = 1; return; }
    o->n += k;
}

/* FNV-1a, 64-bit: for outputs too large to print */
typedef unsigned long long rc_u64;
static rc_u64 rc_hash(const void *data, size_t n)
{
    const unsigned char *b = (const unsigned char *)data;
    rc_u64 h = 0xcbf29ce484222325ull;
    size_t i;
    for (i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
static rc_u64 rc_hash_more(rc_u64 h, const void *data, size_t n)
{
    const unsigned char *b = (const unsigned char *)data;
    size_t i;
    for (i = 0; i < n; i++) { h ^= b[i]; h *= 0x100000001b3ull; }
    return h;
}
#define RC_HASH_FMT "%08x%08x"
#define RC_HASH_ARG(h) (unsigned)((h) >> 32), (unsigned)(h)

/* A growable byte buffer, for encoders that write to memory */
typedef struct { unsigned char *p; size_t n, cap; } rc_buf;
static void rc_buf_put(rc_buf *b, const void *data, size_t n)
{
    if (b->n + n > b->cap) {
        size_t c = b->cap ? b->cap : 4096;
        while (c < b->n + n) c *= 2;
        b->p = (unsigned char *)realloc(b->p, c);
        b->cap = c;
    }
    memcpy(b->p + b->n, data, n);
    b->n += n;
}

/* A fixed pseudo-random sequence (no dependence on the C runtime's rand) */
static unsigned rc_rand(unsigned *s)
{
    *s = *s * 1664525u + 1013904223u;
    return *s >> 8;
}

#define RC_BEGIN(out, cap) rc_out o_; rc_out *o = &o_; o_.p = (out); o_.n = 0; o_.cap = (cap); o_.overflow = 0; if (cap > 0) out[0] = 0
#define RC_END() return o_.overflow ? -1 : o_.n

#endif
