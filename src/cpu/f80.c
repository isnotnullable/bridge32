/*
 * Software 80-bit extended precision arithmetic.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the IEEE 754 standard and the Intel SDM (volume 1 chapters
 * 4 and 8, volume 2 instruction pages). Every operation works on unpacked
 * values: a sign, an exponent with the x87 bias that may run below 1, and
 * a normalised 64-bit significand, plus 64 more bits below it for rounding.
 * One routine, round_pack, does all rounding, so the x87 precision control,
 * the stores to single and double precision and the SSE code share it.
 */
#include "f80.h"

#include <math.h>
#include <string.h>

#if defined(_MSC_VER)
#  include <intrin.h>
#endif

#define BIAS 16383
#define EXP_MAX 0x7FFF
#define JBIT 0x8000000000000000ull
#define QBIT 0x4000000000000000ull

const b32_f80 f80_indefinite = { 0xC000000000000000ull, 0xFFFF };

/* ---- 64/128-bit helpers -------------------------------------------------- */

typedef struct { uint64_t hi, lo; } u128;

static int clz64(uint64_t v)
{
    int n = 0;
    if (!v) return 64;
#if defined(__GNUC__) || defined(__clang__)
    n = __builtin_clzll(v);
#elif defined(_MSC_VER) && (defined(_M_X64) || defined(_M_ARM64))
    { unsigned long i; _BitScanReverse64(&i, v); n = 63 - (int)i; }
#else
    while (!(v & JBIT)) { v <<= 1; n++; }
#endif
    return n;
}

static u128 mul64(uint64_t a, uint64_t b)
{
    u128 r;
#if defined(__SIZEOF_INT128__)
    unsigned __int128 p = (unsigned __int128)a * b;
    r.hi = (uint64_t)(p >> 64);
    r.lo = (uint64_t)p;
#elif defined(_MSC_VER) && defined(_M_X64)
    r.lo = _umul128(a, b, &r.hi);
#else
    uint64_t al = (uint32_t)a, ah = a >> 32, bl = (uint32_t)b, bh = b >> 32;
    uint64_t ll = al * bl, lh = al * bh, hl = ah * bl, hh = ah * bh;
    uint64_t mid = (ll >> 32) + (uint32_t)lh + (uint32_t)hl;
    r.lo = (mid << 32) | (uint32_t)ll;
    r.hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
#endif
    return r;
}

/* (hi:lo) / d with hi < d. */
static uint64_t div128(uint64_t hi, uint64_t lo, uint64_t d, uint64_t *rem)
{
#if defined(__SIZEOF_INT128__)
    unsigned __int128 n = ((unsigned __int128)hi << 64) | lo;
    *rem = (uint64_t)(n % d);
    return (uint64_t)(n / d);
#elif defined(_MSC_VER) && defined(_M_X64) && _MSC_VER >= 1920
    return _udiv128(hi, lo, d, rem);
#else
    uint64_t q = 0;
    int i;
    for (i = 0; i < 64; i++) {
        uint64_t top = hi >> 63;
        hi = (hi << 1) | (lo >> 63);
        lo <<= 1;
        q <<= 1;
        if (top || hi >= d) { hi -= d; q |= 1; }
    }
    *rem = hi;
    return q;
#endif
}

/* Shifts right by n, ORing every bit shifted out into bit 0. */
static u128 shr_jam(u128 v, uint32_t n)
{
    u128 r;
    if (n == 0) return v;
    if (n < 64) {
        r.lo = (v.lo >> n) | (v.hi << (64 - n)) | ((v.lo << (64 - n)) != 0);
        r.hi = v.hi >> n;
    } else if (n == 64) {
        r.lo = v.hi | (v.lo != 0);
        r.hi = 0;
    } else if (n < 128) {
        r.lo = (v.hi >> (n - 64)) | (((v.hi << (128 - n)) | v.lo) != 0);
        r.hi = 0;
    } else {
        r.lo = (v.hi | v.lo) != 0;
        r.hi = 0;
    }
    return r;
}

/* ---- classification and packing ------------------------------------------ */

int f80_class(b32_f80 a)
{
    unsigned e = F80_EXP(a);
    if (e == EXP_MAX) {
        if (!(a.m & JBIT)) return F80_UNSUPPORTED;
        if ((a.m << 1) == 0) return F80_INF;
        return (a.m & QBIT) ? F80_QNAN : F80_SNAN;
    }
    if (e == 0) return a.m ? F80_DENORMAL : F80_ZERO;
    return (a.m & JBIT) ? F80_NORMAL : F80_UNSUPPORTED;
}

b32_f80 f80_make(int sign, int32_t exp, uint64_t m)
{
    b32_f80 r;
    r.m = m;
    r.se = (uint16_t)((sign ? 0x8000 : 0) | (exp & 0x7FFF));
    return r;
}

static b32_f80 zero(int sign) { return f80_make(sign, 0, 0); }
static b32_f80 inf(int sign) { return f80_make(sign, EXP_MAX, JBIT); }

/* Unpacks a finite nonzero operand (normal, denormal or pseudo-denormal)
 * into a normalised significand. */
static void unpack(b32_f80 a, int32_t *e, uint64_t *m)
{
    int32_t ex = F80_EXP(a);
    uint64_t sig = a.m;
    if (ex == 0) {
        int s = clz64(sig);
        ex = 1 - s;
        sig <<= s;
    }
    *e = ex;
    *m = sig;
}

typedef struct { unsigned p; int32_t emin, emax; } fmt_t;
static const fmt_t FMT_EXT = { 64, 1, EXP_MAX - 1 };
static const fmt_t FMT_DBL = { 53, BIAS - 1022, BIAS + 1023 };
static const fmt_t FMT_SGL = { 24, BIAS - 126, BIAS + 127 };

/* Rounds sig:extra to k = 64 - p bits dropped. Returns the increment
 * decision; *inexact is set when anything was dropped. */
static int round_bits(const f80_env *e, int sign, uint64_t *sig, uint64_t extra, unsigned p, int *inexact)
{
    unsigned k = 64 - p;
    uint64_t lsb_bit, disc, half, rest;
    int round, sticky, inc;
    if (k == 0) {
        round = (int)(extra >> 63);
        sticky = (extra << 1) != 0;
        lsb_bit = 1;
    } else {
        uint64_t mask = (1ull << k) - 1;
        disc = *sig & mask;
        half = 1ull << (k - 1);
        rest = disc & (half - 1);
        round = (disc & half) != 0;
        sticky = rest != 0 || extra != 0;
        lsb_bit = 1ull << k;
        *sig &= ~mask;
    }
    *inexact = round || sticky;
    switch (e->rc) {
    case F80_RN: inc = round && (sticky || (*sig & lsb_bit)); break;
    case F80_RD: inc = sign && *inexact; break;
    case F80_RU: inc = !sign && *inexact; break;
    default:     inc = 0; break;
    }
    return inc ? (int)1 : 0;
}

/* The single rounding routine. sig is normalised (bit 63 set); the value is
 * sig.extra * 2^(exp - BIAS - 63). The result keeps the extended exponent
 * bias; a result below the format's normal range comes back with exponent
 * f->emin and bit 63 clear (the packers turn that into a denormal). */
static b32_f80 round_pack(f80_env *e, int sign, int32_t exp, uint64_t sig, uint64_t extra, const fmt_t *f)
{
    int inexact = 0, tiny = 0, inc;
    uint64_t lsb = f->p == 64 ? 1 : 1ull << (64 - f->p);

    if (exp < f->emin) {
        /* tininess is detected after rounding, as on x86 */
        uint64_t s2 = sig;
        int ix;
        int32_t e2 = exp;
        if (round_bits(e, sign, &s2, extra, f->p, &ix)) {
            s2 += lsb;
            if (s2 == 0) e2++;
        }
        tiny = e2 < f->emin;
        if (tiny && ix) e->exc |= F80_WIDE_PE;
        {
            u128 v;
            v.hi = sig; v.lo = extra;
            v = shr_jam(v, (uint32_t)(f->emin - exp));
            sig = v.hi; extra = v.lo;
            exp = f->emin;
        }
    }
    inc = round_bits(e, sign, &sig, extra, f->p, &inexact);
    if (inc) {
        sig += lsb;
        if (sig == 0) { sig = JBIT; exp++; }
    }
    if (inexact) {
        e->exc |= F80_PE;
        if (tiny) e->exc |= F80_UE;
        if (inc) e->exc |= F80_C1;
    }
    if (tiny) e->exc |= F80_TINY;
    if (exp > f->emax) {
        int to_inf;
        if (inexact) e->exc |= F80_WIDE_PE;
        e->exc |= F80_OE | F80_PE;
        switch (e->rc) {
        case F80_RN: to_inf = 1; break;
        case F80_RD: to_inf = sign; break;
        case F80_RU: to_inf = !sign; break;
        default:     to_inf = 0; break;
        }
        if (to_inf) { e->exc |= F80_C1; return inf(sign); }
        e->exc &= ~(unsigned)F80_C1;
        return f80_make(sign, f->emax, f->p == 64 ? ~0ull : ~(lsb - 1));
    }
    if (sig == 0) return zero(sign);
    return f80_make(sign, exp, sig);
}

/* Extended results: a denormal (bit 63 clear) has exponent field 0. */
static b32_f80 fix_ext(b32_f80 r)
{
    if (F80_EXP(r) == 1 && !(r.m & JBIT)) r.se &= 0x8000;
    return r;
}

static b32_f80 round_ext(f80_env *e, int sign, int32_t exp, uint64_t sig, uint64_t extra, unsigned p)
{
    fmt_t f = FMT_EXT;
    if (e->fmt) return round_pack(e, sign, exp, sig, extra, e->fmt == F80_FMT_SGL ? &FMT_SGL : &FMT_DBL);
    f.p = p;
    return fix_ext(round_pack(e, sign, exp, sig, extra, &f));
}

/* ---- NaNs ---------------------------------------------------------------- */

static b32_f80 quiet(b32_f80 a) { a.m |= QBIT; return a; }

int f80_nan1(f80_env *e, b32_f80 a, b32_f80 *out)
{
    int c = f80_class(a);
    if (c == F80_UNSUPPORTED) { e->exc |= F80_IE; *out = f80_indefinite; return 1; }
    if (c == F80_SNAN) { e->exc |= F80_IE; *out = quiet(a); return 1; }
    if (c == F80_QNAN) { *out = a; return 1; }
    return 0;
}

int f80_nan2(f80_env *e, b32_f80 a, b32_f80 b, b32_f80 *out)
{
    int ca = f80_class(a), cb = f80_class(b);
    int na = ca == F80_QNAN || ca == F80_SNAN, nb = cb == F80_QNAN || cb == F80_SNAN;
    if (ca == F80_UNSUPPORTED || cb == F80_UNSUPPORTED) { e->exc |= F80_IE; *out = f80_indefinite; return 1; }
    if (!na && !nb) return 0;
    if (ca == F80_SNAN || cb == F80_SNAN) e->exc |= F80_IE;
    if (na && nb) {
        if (ca != cb) *out = ca == F80_QNAN ? a : b;   /* the QNaN wins */
        else {
            uint64_t ma = a.m | QBIT, mb = b.m | QBIT;
            *out = ma > mb ? a : mb > ma ? b : (F80_SIGN(a) ? b : a);
        }
    } else {
        *out = na ? a : b;
    }
    *out = quiet(*out);
    return 1;
}

static void denormal_check(f80_env *e, b32_f80 a)
{
    if (f80_class(a) == F80_DENORMAL) e->exc |= F80_DE;
}

/* ---- add and subtract ---------------------------------------------------- */

static b32_f80 addsub(f80_env *e, b32_f80 a, b32_f80 b, int negate_b)
{
    int ca, cb, sa, sb;
    int32_t ea, eb;
    uint64_t ma, mb;
    b32_f80 r;
    if (f80_nan2(e, a, b, &r)) return r;
    ca = f80_class(a); cb = f80_class(b);
    sa = F80_SIGN(a); sb = F80_SIGN(b) ^ negate_b;
    if (ca == F80_INF || cb == F80_INF) {
        if (ca == F80_INF && cb == F80_INF && sa != sb) { e->exc |= F80_IE; return f80_indefinite; }
        if (ca != F80_INF) denormal_check(e, a);
        if (cb != F80_INF) denormal_check(e, b);
        return inf(ca == F80_INF ? sa : sb);
    }
    denormal_check(e, a);
    denormal_check(e, b);
    if (ca == F80_ZERO && cb == F80_ZERO) return zero(sa == sb ? sa : e->rc == F80_RD);
    if (cb == F80_ZERO) { unpack(a, &ea, &ma); return round_ext(e, sa, ea, ma, 0, e->pc); }
    if (ca == F80_ZERO) { unpack(b, &eb, &mb); return round_ext(e, sb, eb, mb, 0, e->pc); }
    unpack(a, &ea, &ma);
    unpack(b, &eb, &mb);
    /* make a the larger magnitude */
    if (eb > ea || (eb == ea && mb > ma)) {
        int32_t te = ea; uint64_t tm = ma; int ts = sa;
        ea = eb; ma = mb; sa = sb;
        eb = te; mb = tm; sb = ts;
    }
    {
        u128 x, y;
        x.hi = ma; x.lo = 0;
        y.hi = mb; y.lo = 0;
        y = shr_jam(y, (uint32_t)(ea - eb));
        if (sa == sb) {
            uint64_t lo = x.lo + y.lo;
            uint64_t hi = x.hi + y.hi + (lo < x.lo);
            if (hi < x.hi) {          /* carry out: shift right one */
                u128 t;
                t.hi = hi; t.lo = lo;
                t = shr_jam(t, 1);
                t.hi |= JBIT;
                hi = t.hi; lo = t.lo;
                ea++;
            }
            return round_ext(e, sa, ea, hi, lo, e->pc);
        } else {
            uint64_t lo = x.lo - y.lo;
            uint64_t hi = x.hi - y.hi - (x.lo < y.lo);
            int s;
            if (hi == 0 && lo == 0) return zero(e->rc == F80_RD);
            s = hi ? clz64(hi) : 64 + clz64(lo);
            if (s >= 64) { hi = lo << (s - 64); lo = 0; }
            else if (s > 0) { hi = (hi << s) | (lo >> (64 - s)); lo <<= s; }
            ea -= s;
            return round_ext(e, sa, ea, hi, lo, e->pc);
        }
    }
}

static b32_f80 f80_add_i(f80_env *e, b32_f80 a, b32_f80 b) { return addsub(e, a, b, 0); }
static b32_f80 f80_sub_i(f80_env *e, b32_f80 a, b32_f80 b) { return addsub(e, a, b, 1); }

/* ---- multiply, divide, square root ---------------------------------------- */

static b32_f80 f80_mul_i(f80_env *e, b32_f80 a, b32_f80 b)
{
    int ca, cb, s;
    int32_t ea, eb, er;
    uint64_t ma, mb;
    u128 p;
    b32_f80 r;
    if (f80_nan2(e, a, b, &r)) return r;
    ca = f80_class(a); cb = f80_class(b);
    s = F80_SIGN(a) ^ F80_SIGN(b);
    if (ca == F80_INF || cb == F80_INF) {
        if (ca == F80_ZERO || cb == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
        denormal_check(e, a); denormal_check(e, b);
        return inf(s);
    }
    denormal_check(e, a); denormal_check(e, b);
    if (ca == F80_ZERO || cb == F80_ZERO) return zero(s);
    unpack(a, &ea, &ma);
    unpack(b, &eb, &mb);
    p = mul64(ma, mb);
    er = ea + eb - BIAS + 1;
    if (!(p.hi & JBIT)) {
        p.hi = (p.hi << 1) | (p.lo >> 63);
        p.lo <<= 1;
        er--;
    }
    return round_ext(e, s, er, p.hi, p.lo, e->pc);
}

static b32_f80 f80_div_i(f80_env *e, b32_f80 a, b32_f80 b)
{
    int ca, cb, s;
    int32_t ea, eb, er;
    uint64_t ma, mb, q, q2, rem;
    b32_f80 r;
    if (f80_nan2(e, a, b, &r)) return r;
    ca = f80_class(a); cb = f80_class(b);
    s = F80_SIGN(a) ^ F80_SIGN(b);
    if (ca == F80_INF) {
        if (cb == F80_INF) { e->exc |= F80_IE; return f80_indefinite; }
        denormal_check(e, b);
        return inf(s);
    }
    if (cb == F80_INF) { denormal_check(e, a); return zero(s); }
    if (cb == F80_ZERO) {
        if (ca == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
        denormal_check(e, a);
        e->exc |= F80_ZE;
        return inf(s);
    }
    denormal_check(e, a); denormal_check(e, b);
    if (ca == F80_ZERO) return zero(s);
    unpack(a, &ea, &ma);
    unpack(b, &eb, &mb);
    if (ma >= mb) {
        q = div128(ma >> 1, ma << 63, mb, &rem);
        er = ea - eb + BIAS;
    } else {
        q = div128(ma, 0, mb, &rem);
        er = ea - eb + BIAS - 1;
    }
    q2 = div128(rem, 0, mb, &rem);
    return round_ext(e, s, er, q, q2 | (rem != 0), e->pc);
}

/* Integer square root of the 128-bit n (n < 2^128): floor(sqrt(n)) and
 * the remainder n - root^2. */
static uint64_t isqrt128(u128 n, u128 *remainder)
{
    /* digit by digit, two bits of n per result bit */
    u128 rem = { 0, 0 };
    uint64_t root = 0;
    int i;
    for (i = 0; i < 64; i++) {
        u128 t;
        /* rem = rem * 4 + next two bits of n */
        rem.hi = (rem.hi << 2) | (rem.lo >> 62);
        rem.lo = (rem.lo << 2) | (n.hi >> 62);
        n.hi = (n.hi << 2) | (n.lo >> 62);
        n.lo <<= 2;
        /* trial = root * 4 + 1 (as 128 bits) */
        t.hi = root >> 62;
        t.lo = (root << 2) | 1;
        root <<= 1;
        if (rem.hi > t.hi || (rem.hi == t.hi && rem.lo >= t.lo)) {
            uint64_t lo = rem.lo - t.lo;
            rem.hi = rem.hi - t.hi - (rem.lo < t.lo);
            rem.lo = lo;
            root |= 1;
        }
    }
    *remainder = rem;
    return root;
}

static b32_f80 f80_sqrt_i(f80_env *e, b32_f80 a)
{
    int c;
    int32_t ea, x;
    uint64_t ma, root, extra;
    u128 n, rem;
    b32_f80 r;
    if (f80_nan1(e, a, &r)) return r;
    c = f80_class(a);
    if (c == F80_ZERO) return a;
    if (F80_SIGN(a)) { denormal_check(e, a); e->exc |= F80_IE; return f80_indefinite; }
    if (c == F80_INF) return a;
    denormal_check(e, a);
    unpack(a, &ea, &ma);
    /* value = ma * 2^(ea - BIAS - 63); make the power of two even */
    x = ea - BIAS - 63;
    if (x & 1) { n.hi = ma >> 1; n.lo = ma << 63; x -= 63; }
    else       { n.hi = ma;      n.lo = 0;        x -= 64; }
    root = isqrt128(n, &rem);
    /* round bit: is sqrt(n) >= root + 1/2, i.e. rem > root */
    if (rem.hi == 0 && rem.lo == 0) extra = 0;
    else if (rem.hi != 0 || rem.lo > root) extra = JBIT | 1;
    else extra = 1;
    return round_ext(e, 0, x / 2 + BIAS + 63, root, extra, e->pc);
}

/* ---- integers ------------------------------------------------------------ */

static b32_f80 from_u64(int sign, uint64_t v)
{
    int s;
    if (v == 0) return zero(sign);
    s = clz64(v);
    return f80_make(sign, BIAS + 63 - s, v << s);
}

b32_f80 f80_from_i64(int64_t v)
{
    return v < 0 ? from_u64(1, 0 - (uint64_t)v) : from_u64(0, (uint64_t)v);
}

/* Rounds a finite value to an integer magnitude. Returns the magnitude, or
 * sets *big when it does not fit in 64 bits. */
static uint64_t to_integer(f80_env *e, b32_f80 a, int trunc, int *big)
{
    int32_t ex, sh;
    uint64_t m, i, disc_hi;
    int sign = F80_SIGN(a), round, sticky, inc;
    *big = 0;
    if (f80_class(a) == F80_ZERO) return 0;
    unpack(a, &ex, &m);
    sh = 63 - (ex - BIAS);       /* fractional bits */
    if (sh <= 0) {
        if (sh < 0) { *big = 1; return 0; }
        return m;
    }
    if (sh >= 65) { i = 0; round = 0; sticky = 1; }
    else if (sh == 64) { i = 0; round = (m >> 63) != 0; sticky = (m << 1) != 0; }
    else {
        i = m >> sh;
        disc_hi = m << (64 - sh);
        round = (disc_hi >> 63) != 0;
        sticky = (disc_hi << 1) != 0;
    }
    switch (trunc ? F80_RZ : e->rc) {
    case F80_RN: inc = round && (sticky || (i & 1)); break;
    case F80_RD: inc = sign && (round || sticky); break;
    case F80_RU: inc = !sign && (round || sticky); break;
    default:     inc = 0; break;
    }
    if (round || sticky) {
        e->exc |= F80_PE;
        if (inc) e->exc |= F80_C1;
    }
    if (inc) { i++; if (i == 0) *big = 1; }
    return i;
}

static b32_f80 f80_round_int_i(f80_env *e, b32_f80 a)
{
    int c, big;
    uint64_t i;
    b32_f80 r;
    if (f80_nan1(e, a, &r)) return r;
    c = f80_class(a);
    if (c == F80_ZERO || c == F80_INF) return a;
    denormal_check(e, a);
    {
        int32_t ex; uint64_t m;
        unpack(a, &ex, &m);
        if (ex - BIAS >= 63) return a;
    }
    i = to_integer(e, a, 0, &big);
    if (big) return f80_make(F80_SIGN(a), BIAS + 64, JBIT);   /* rounded up to 2^64 */
    return from_u64(F80_SIGN(a), i);
}

int64_t f80_to_int(f80_env *e, b32_f80 a, unsigned bits, int trunc)
{
    int c = f80_class(a), big, sign = F80_SIGN(a);
    uint64_t i, lim = 1ull << (bits - 1);
    unsigned saved = e->exc;
    if (c == F80_QNAN || c == F80_SNAN || c == F80_INF || c == F80_UNSUPPORTED) {
        e->exc |= F80_IE;
        return -(int64_t)(lim - 1) - 1;
    }
    i = to_integer(e, a, trunc, &big);
    if (big || (sign ? i > lim : i >= lim)) {
        e->exc = saved | F80_IE;
        return -(int64_t)(lim - 1) - 1;
    }
    return sign ? (int64_t)(0 - i) : (int64_t)i;
}

/* ---- single and double precision ------------------------------------------ */

static b32_f80 from_ieee(f80_env *e, uint64_t bits, int ebits, int mbits)
{
    int sign = (int)(bits >> (ebits + mbits)) & 1;
    uint32_t emax = (1u << ebits) - 1;
    uint32_t ex = (uint32_t)(bits >> mbits) & emax;
    uint64_t man = bits & ((1ull << mbits) - 1);
    int32_t bias = (int32_t)(emax >> 1);
    if (ex == emax) {
        if (man == 0) return inf(sign);
        {
            b32_f80 r = f80_make(sign, EXP_MAX, JBIT | (man << (63 - mbits)));
            if (!(r.m & QBIT)) { e->exc |= F80_IE; r.m |= QBIT; }
            return r;
        }
    }
    if (ex == 0) {
        int s;
        if (man == 0) return zero(sign);
        e->exc |= F80_DE;
        s = clz64(man);
        /* value = man * 2^(1 - bias - mbits) */
        return f80_make(sign, BIAS + 1 - bias - mbits + 63 - s, man << s);
    }
    return f80_make(sign, (int32_t)ex - bias + BIAS, JBIT | (man << (63 - mbits)));
}

b32_f80 f80_from_f32(f80_env *e, uint32_t bits) { return from_ieee(e, bits, 8, 23); }
b32_f80 f80_from_f64(f80_env *e, uint64_t bits) { return from_ieee(e, bits, 11, 52); }

static uint64_t to_ieee(f80_env *e, b32_f80 a, const fmt_t *f, int ebits, int mbits)
{
    int c = f80_class(a), sign = F80_SIGN(a);
    uint64_t sbit = (uint64_t)sign << (ebits + mbits), emax = (1ull << ebits) - 1;
    int32_t bias = (int32_t)(emax >> 1);
    int32_t ex;
    uint64_t m;
    b32_f80 r;
    switch (c) {
    case F80_ZERO: return sbit;
    case F80_INF:  return sbit | (emax << mbits);
    case F80_UNSUPPORTED:
        e->exc |= F80_IE;
        return (1ull << (ebits + mbits)) | (emax << mbits) | (1ull << (mbits - 1));
    case F80_SNAN:
        e->exc |= F80_IE;
        /* fall through */
    case F80_QNAN:
        return sbit | (emax << mbits) | ((a.m >> (63 - mbits)) & ((1ull << mbits) - 1)) | (1ull << (mbits - 1));
    default: break;
    }
    /* stores do not raise DE for a denormal source */
    unpack(a, &ex, &m);
    r = round_pack(e, sign, ex, m, 0, f);
    if (f80_class(r) == F80_INF) return sbit | (emax << mbits);
    if (r.m == 0) return sbit;
    if (!(r.m & JBIT)) return sbit | (r.m >> (63 - mbits));             /* denormal */
    return sbit | ((uint64_t)(F80_EXP(r) - BIAS + bias) << mbits) | ((r.m >> (63 - mbits)) & ((1ull << mbits) - 1));
}

uint32_t f80_to_f32(f80_env *e, b32_f80 a) { return (uint32_t)to_ieee(e, a, &FMT_SGL, 8, 23); }
uint64_t f80_to_f64(f80_env *e, b32_f80 a) { return to_ieee(e, a, &FMT_DBL, 11, 52); }

double f80_to_double(b32_f80 a)
{
    f80_env e;
    uint64_t bits;
    double d;
    e.rc = F80_RN; e.pc = 64; e.exc = 0; e.fmt = 0;
    bits = f80_to_f64(&e, a);
    memcpy(&d, &bits, 8);
    return d;
}

b32_f80 f80_from_double(f80_env *e, double d)
{
    uint64_t bits;
    unsigned saved = e->exc;
    b32_f80 r;
    memcpy(&bits, &d, 8);
    r = f80_from_f64(e, bits);
    e->exc = saved;       /* a denormal or NaN here is not an operand fault */
    return r;
}

/* ---- packed BCD ------------------------------------------------------------ */

b32_f80 f80_from_bcd(const uint8_t bcd[10])
{
    uint64_t v = 0;
    int i;
    for (i = 8; i >= 0; i--) v = v * 100 + (uint64_t)(bcd[i] >> 4) * 10 + (bcd[i] & 15);
    return from_u64((bcd[9] >> 7) & 1, v);
}

void f80_to_bcd(f80_env *e, b32_f80 a, uint8_t bcd[10])
{
    int c = f80_class(a), big, i;
    uint64_t v;
    memset(bcd, 0, 10);
    if (c == F80_QNAN || c == F80_SNAN || c == F80_INF || c == F80_UNSUPPORTED) goto indefinite;
    {
        unsigned saved = e->exc;
        v = to_integer(e, a, 0, &big);
        if (big || v > 999999999999999999ull) { e->exc = saved; goto indefinite; }
    }
    for (i = 0; i < 9; i++) {
        unsigned lo = (unsigned)(v % 10); v /= 10;
        unsigned hi = (unsigned)(v % 10); v /= 10;
        bcd[i] = (uint8_t)(hi << 4 | lo);
    }
    bcd[9] = (uint8_t)(F80_SIGN(a) << 7);
    return;
indefinite:
    e->exc |= F80_IE;
    bcd[7] = 0xC0; bcd[8] = 0xFF; bcd[9] = 0xFF;
}

/* ---- comparison ------------------------------------------------------------ */

static int f80_compare_i(f80_env *e, b32_f80 a, b32_f80 b, int quiet_cmp)
{
    int ca = f80_class(a), cb = f80_class(b), sa, sb;
    int32_t ea, eb;
    uint64_t ma, mb;
    if (ca == F80_UNSUPPORTED || cb == F80_UNSUPPORTED) { e->exc |= F80_IE; return 2; }
    if (ca == F80_SNAN || cb == F80_SNAN) { e->exc |= F80_IE; return 2; }
    if (ca == F80_QNAN || cb == F80_QNAN) { if (!quiet_cmp) e->exc |= F80_IE; return 2; }
    denormal_check(e, a); denormal_check(e, b);
    if (ca == F80_ZERO && cb == F80_ZERO) return 0;
    sa = F80_SIGN(a); sb = F80_SIGN(b);
    if (ca == F80_ZERO) return sb ? 1 : -1;
    if (cb == F80_ZERO) return sa ? -1 : 1;
    if (sa != sb) return sa ? -1 : 1;
    if (ca == F80_INF || cb == F80_INF) {
        if (ca == cb) return 0;
        return (ca == F80_INF) ^ sa ? 1 : -1;
    }
    unpack(a, &ea, &ma);
    unpack(b, &eb, &mb);
    if (ea == eb && ma == mb) return 0;
    {
        int greater = ea > eb || (ea == eb && ma > mb);
        return greater ^ sa ? 1 : -1;
    }
}

/* ---- fscale, fxtract, fprem ------------------------------------------------ */

static b32_f80 f80_scale_i(f80_env *e, b32_f80 a, b32_f80 b)
{
    int ca, cb;
    b32_f80 r;
    if (f80_nan2(e, a, b, &r)) return r;
    ca = f80_class(a); cb = f80_class(b);
    denormal_check(e, a); denormal_check(e, b);
    if (cb == F80_INF) {
        if (F80_SIGN(b)) {
            if (ca == F80_INF) { e->exc |= F80_IE; return f80_indefinite; }
            return zero(F80_SIGN(a));
        }
        if (ca == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
        return inf(F80_SIGN(a));
    }
    if (ca == F80_ZERO || ca == F80_INF) return a;
    {
        int32_t ea, eb, n;
        uint64_t ma, mb;
        unpack(a, &ea, &ma);
        if (cb == F80_ZERO) n = 0;
        else {
            unpack(b, &eb, &mb);
            if (eb - BIAS > 20) n = 1 << 20;
            else if (eb - BIAS < 0) n = 0;
            else n = (int32_t)(mb >> (63 - (eb - BIAS)));
            if (F80_SIGN(b)) n = -n;
        }
        return round_ext(e, F80_SIGN(a), ea + n, ma, 0, 64);
    }
}

static void f80_extract_i(f80_env *e, b32_f80 a, b32_f80 *exp_out, b32_f80 *sig_out)
{
    int c = f80_class(a);
    b32_f80 r;
    if (f80_nan1(e, a, &r)) { *exp_out = r; *sig_out = r; return; }
    if (c == F80_ZERO) {
        e->exc |= F80_ZE;
        *exp_out = inf(1);
        *sig_out = a;
        return;
    }
    if (c == F80_INF) { *exp_out = inf(0); *sig_out = a; return; }
    denormal_check(e, a);
    {
        int32_t ex; uint64_t m;
        unpack(a, &ex, &m);
        *exp_out = f80_from_i64(ex - BIAS);
        *sig_out = f80_make(F80_SIGN(a), BIAS, m);
    }
}

static b32_f80 f80_rem_i(f80_env *e, b32_f80 a, b32_f80 b, int ieee, unsigned *q, int *partial)
{
    int ca, cb, sa;
    int32_t ea, eb, d;
    uint64_t ma, mb, quo, r;
    b32_f80 res;
    *q = 0; *partial = 0;
    if (f80_nan2(e, a, b, &res)) return res;
    ca = f80_class(a); cb = f80_class(b);
    if (ca == F80_INF || cb == F80_ZERO) { denormal_check(e, a); denormal_check(e, b); e->exc |= F80_IE; return f80_indefinite; }
    denormal_check(e, a); denormal_check(e, b);
    if (ca == F80_ZERO || cb == F80_INF) return a;
    sa = F80_SIGN(a);
    unpack(a, &ea, &ma);
    unpack(b, &eb, &mb);
    d = ea - eb;
    if (d < 0) {
        /* |a| < |b|: the quotient is 0, or 1 for fprem1 when |a| > |b|/2 */
        if (!ieee || d < -1 || ma <= mb) return round_ext(e, sa, ea, ma, 0, 64);
        {
            /* r = |b| - |a| with a's exponent one below b's */
            u128 x, y;
            int s;
            x.hi = mb; x.lo = 0;
            y.hi = ma; y.lo = 0;
            y = shr_jam(y, 1);
            r = x.hi - y.hi - (x.lo < y.lo);
            {
                uint64_t lo = x.lo - y.lo;
                if (r == 0 && lo == 0) return zero(sa);
                s = r ? clz64(r) : 64 + clz64(lo);
                if (s >= 64) { r = lo << (s - 64); lo = 0; }
                else if (s > 0) { r = (r << s) | (lo >> (64 - s)); lo <<= s; }
                *q = 1;
                return round_ext(e, !sa, eb - s, r, lo, 64);
            }
        }
    }
    if (d >= 64) {
        /* partial remainder: a step of N = 32 + (d mod 32) quotient bits,
         * which is what Intel CPUs do (the SDM allows any N in 32..63) */
        int32_t sh = 32 + (d & 31);
        int32_t eb2 = eb + (d - sh);
        quo = div128(ma >> (64 - sh), ma << sh, mb, &r);
        (void)quo;
        *partial = 1;
        if (r == 0) return zero(sa);
        {
            int s = clz64(r);
            return round_ext(e, sa, eb2 - s, r << s, 0, 64);
        }
    }
    if (d == 0) { quo = ma / mb; r = ma % mb; }
    else quo = div128(ma >> (64 - d), ma << d, mb, &r);
    if (ieee) {
        int up;
        /* round the quotient to nearest even: compare 2r with mb */
        if (r >> 63) up = 1;                       /* 2r >= 2^64 > mb */
        else if ((r << 1) > mb) up = 1;
        else if ((r << 1) == mb) up = (int)(quo & 1);
        else up = 0;
        if (up) {
            quo++;
            r = mb - r;
            sa = !sa;
        }
    }
    *q = (unsigned)(quo & 7);
    if (r == 0) return zero(F80_SIGN(a));
    {
        int s = clz64(r);
        return round_ext(e, sa, eb - s, r << s, 0, 64);
    }
}

/* ---- public entry points ----------------------------------------------------
 * Exceptions have priorities: an invalid operation or a zero divide hides
 * a denormal operand. And a pseudo-denormal that passes through unchanged
 * comes out with its exponent fixed to 1. */

static unsigned enter(f80_env *e) { unsigned s = e->exc; e->exc = 0; return s; }
static void leave(f80_env *e, unsigned saved)
{
    if (e->exc & (F80_IE | F80_ZE)) e->exc &= ~(unsigned)F80_DE;
    e->exc |= saved;
}
static b32_f80 canon(b32_f80 r)
{
    if (F80_EXP(r) == 0 && (r.m & JBIT)) r.se |= 1;
    return r;
}

#define WRAP2(name) b32_f80 name(f80_env *e, b32_f80 a, b32_f80 b) \
    { unsigned s = enter(e); b32_f80 r = canon(name##_i(e, a, b)); leave(e, s); return r; }
#define WRAP1(name) b32_f80 name(f80_env *e, b32_f80 a) \
    { unsigned s = enter(e); b32_f80 r = canon(name##_i(e, a)); leave(e, s); return r; }
WRAP2(f80_add)
WRAP2(f80_sub)
WRAP2(f80_mul)
WRAP2(f80_div)
WRAP2(f80_scale)
WRAP1(f80_sqrt)
WRAP1(f80_round_int)

b32_f80 f80_rem(f80_env *e, b32_f80 a, b32_f80 b, int ieee, unsigned *q, int *partial)
{
    unsigned s = enter(e);
    b32_f80 r = canon(f80_rem_i(e, a, b, ieee, q, partial));
    leave(e, s);
    return r;
}

int f80_compare(f80_env *e, b32_f80 a, b32_f80 b, int quiet_cmp)
{
    unsigned s = enter(e);
    int r = f80_compare_i(e, a, b, quiet_cmp);
    leave(e, s);
    return r;
}

void f80_extract(f80_env *e, b32_f80 a, b32_f80 *exp_out, b32_f80 *sig_out)
{
    unsigned s = enter(e);
    f80_extract_i(e, a, exp_out, sig_out);
    *exp_out = canon(*exp_out);
    *sig_out = canon(*sig_out);
    leave(e, s);
}
