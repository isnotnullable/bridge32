/*
 * Lazy flag tests: the lazy result must match a direct computation.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "b32_internal.h"

static void parity_table(void)
{
    unsigned i;
    for (i = 0; i < 256; i++) {
        unsigned bits = 0, x = i;
        while (x) { bits += x & 1; x >>= 1; }
        CHECK_EQ(b32_parity_table[i], (bits & 1) ? 0 : 4);
    }
}

static uint32_t ref_flags(int sub, unsigned bits, uint32_t a, uint32_t b, uint32_t cin)
{
    uint64_t mask = ((uint64_t)1 << bits) - 1, wide;
    uint32_t sign = 1u << (bits - 1), res, f = 0;
    int64_t sa = (int64_t)(a & sign ? (int64_t)a - (int64_t)(mask + 1) : (int64_t)a);
    int64_t sb = (int64_t)(b & sign ? (int64_t)b - (int64_t)(mask + 1) : (int64_t)b), sr;
    if (!sub) { wide = (uint64_t)a + b + cin; sr = sa + sb + cin; }
    else      { wide = (uint64_t)a - b - cin; sr = sa - sb - cin; }
    res = (uint32_t)(wide & mask);
    if (!sub ? (wide >> bits) & 1 : (uint64_t)a < (uint64_t)b + cin) f |= B32_FLAG_CF;
    if (sr < -(int64_t)sign || sr > (int64_t)sign - 1) f |= B32_FLAG_OF;
    if ((a ^ b ^ res) & 0x10) f |= B32_FLAG_AF;
    if (res == 0) f |= B32_FLAG_ZF;
    if (res & sign) f |= B32_FLAG_SF;
    f |= b32_parity_table[res & 0xFF];
    return f;
}

static void lazy_matches_reference(void)
{
    b32_cpu c;
    uint64_t s = 0x1234567;
    int i, sz;
    memset(&c, 0, sizeof c);
    for (i = 0; i < 20000; i++) {
        for (sz = 0; sz < 3; sz++) {
            unsigned bits = sz == 0 ? 8 : sz == 1 ? 16 : 32;
            uint32_t mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
            uint32_t a, b, cin;
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            a = (uint32_t)s & mask; b = (uint32_t)(s >> 32) & mask; cin = (uint32_t)(s >> 20) & 1;
            if (i % 7 == 0) b = a;
            b32_set_cc(&c, B32_CC_ADD | (uint32_t)sz, a + b, a, b);
            CHECK_EQ(b32_flags_status(&c), ref_flags(0, bits, a, b, 0));
            b32_set_cc(&c, B32_CC_SUB | (uint32_t)sz, a - b, a, b);
            CHECK_EQ(b32_flags_status(&c), ref_flags(1, bits, a, b, 0));
            c.cc_cf = cin;
            b32_set_cc(&c, B32_CC_ADC | (uint32_t)sz, a + b + cin, a, b);
            c.cc_cf = cin;
            CHECK_EQ(b32_flags_status(&c), ref_flags(0, bits, a, b, cin));
            CHECK_EQ(b32_get_cf(&c), ref_flags(0, bits, a, b, cin) & 1);
            b32_set_cc(&c, B32_CC_SBB | (uint32_t)sz, a - b - cin, a, b);
            c.cc_cf = cin;
            CHECK_EQ(b32_flags_status(&c), ref_flags(1, bits, a, b, cin));
            CHECK_EQ(b32_get_cf(&c), ref_flags(1, bits, a, b, cin) & 1);
            if (b32t_failed) return;
        }
    }
}

static void cond_fast_paths(void)
{
    /* The cmp/test fast paths must agree with evaluation from flags. */
    static const uint32_t vals[] = { 0, 1, 2, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0x12345678 };
    b32_cpu c;
    unsigned i, j, cc;
    memset(&c, 0, sizeof c);
    for (i = 0; i < 7; i++) for (j = 0; j < 7; j++) for (cc = 0; cc < 16; cc++) {
        uint32_t a = vals[i], b = vals[j];
        int fast, slow;
        b32_set_cc(&c, B32_CC_SUB | 2, a - b, a, b);
        fast = b32_cond(&c, cc);
        b32_set_status(&c, b32_flags_status(&c));
        slow = b32_cond(&c, cc);
        CHECK_EQ(fast, slow);
        b32_set_cc(&c, B32_CC_LOGIC | 2, a & b, 0, 0);
        fast = b32_cond(&c, cc);
        b32_set_status(&c, b32_flags_status(&c));
        slow = b32_cond(&c, cc);
        CHECK_EQ(fast, slow);
    }
}

B32T_SUITE(b32t_flags) = {
    { "flags.parity_table", parity_table },
    { "flags.lazy_matches_reference", lazy_matches_reference },
    { "flags.cond_fast_paths", cond_fast_paths },
    B32T_END
};
