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
    u32 i;
    for (i = 0; i < 256; i++) {
        u32 bits = 0, x = i;
        while (x) { bits += x & 1; x >>= 1; }
        CHECK_EQ(b32_parity_table[i], (bits & 1) ? 0 : 4);
    }
}

static u32 ref_flags(int sub, u32 bits, u32 a, u32 b, u32 cin)
{
    u64 mask = ((u64)1 << bits) - 1, wide;
    u32 sign = 1u << (bits - 1), res, f = 0;
    s64 sa = (s64)(a & sign ? (s64)a - (s64)(mask + 1) : (s64)a);
    s64 sb = (s64)(b & sign ? (s64)b - (s64)(mask + 1) : (s64)b), sr;
    if (!sub) { wide = (u64)a + b + cin; sr = sa + sb + cin; }
    else      { wide = (u64)a - b - cin; sr = sa - sb - cin; }
    res = (u32)(wide & mask);
    if (!sub ? (wide >> bits) & 1 : (u64)a < (u64)b + cin) f |= B32_FLAG_CF;
    if (sr < -(s64)sign || sr > (s64)sign - 1) f |= B32_FLAG_OF;
    if ((a ^ b ^ res) & 0x10) f |= B32_FLAG_AF;
    if (res == 0) f |= B32_FLAG_ZF;
    if (res & sign) f |= B32_FLAG_SF;
    f |= b32_parity_table[res & 0xFF];
    return f;
}

static void lazy_matches_reference(void)
{
    b32_cpu c;
    u64 s = 0x1234567;
    int i, sz;
    memset(&c, 0, sizeof c);
    for (i = 0; i < 20000; i++) {
        for (sz = 0; sz < 3; sz++) {
            u32 bits = sz == 0 ? 8 : sz == 1 ? 16 : 32;
            u32 mask = bits == 32 ? 0xFFFFFFFFu : (1u << bits) - 1;
            u32 a, b, cin;
            s ^= s << 13; s ^= s >> 7; s ^= s << 17;
            a = (u32)s & mask; b = (u32)(s >> 32) & mask; cin = (u32)(s >> 20) & 1;
            if (i % 7 == 0) b = a;
            b32_set_cc(&c, B32_CC_ADD | (u32)sz, a + b, a, b);
            CHECK_EQ(b32_flags_status(&c), ref_flags(0, bits, a, b, 0));
            b32_set_cc(&c, B32_CC_SUB | (u32)sz, a - b, a, b);
            CHECK_EQ(b32_flags_status(&c), ref_flags(1, bits, a, b, 0));
            c.cc_cf = cin;
            b32_set_cc(&c, B32_CC_ADC | (u32)sz, a + b + cin, a, b);
            c.cc_cf = cin;
            CHECK_EQ(b32_flags_status(&c), ref_flags(0, bits, a, b, cin));
            CHECK_EQ(b32_get_cf(&c), ref_flags(0, bits, a, b, cin) & 1);
            b32_set_cc(&c, B32_CC_SBB | (u32)sz, a - b - cin, a, b);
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
    static const u32 vals[] = { 0, 1, 2, 0x7FFFFFFF, 0x80000000u, 0xFFFFFFFFu, 0x12345678 };
    b32_cpu c;
    u32 i, j, cc;
    memset(&c, 0, sizeof c);
    for (i = 0; i < 7; i++) for (j = 0; j < 7; j++) for (cc = 0; cc < 16; cc++) {
        u32 a = vals[i], b = vals[j];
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
