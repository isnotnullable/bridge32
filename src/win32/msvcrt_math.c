/*
 * msvcrt math: the <math.h> functions, MSVC's register-based helpers
 * (_CIsin and friends take their arguments on the x87 stack, _ftol
 * converts st(0) to an integer), floating-point control (_controlfp,
 * _clearfp, ...) and setjmp/longjmp.
 *
 * The functions use the host's libm, so results can differ from msvcrt's
 * x87 code in the last bit. Domain and range errors set errno and return
 * what msvcrt returns (a domain error gives the x87's default NaN,
 * printed as -1.#IND).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <math.h>

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

enum { E_DOM = 33, E_RANGE = 34 };

static double indefinite(void)
{
    uint64_t bits = 0xFFF8000000000000ull;
    double d;
    memcpy(&d, &bits, 8);
    return d;
}

/* errno and msvcrt's NaN for a result computed from finite-or-not inputs */
static double check(b32_win32 *w, double res, double x, double y)
{
    if (isnan(res) && !isnan(x) && !isnan(y)) { w32_set_errno(w, E_DOM); return indefinite(); }
    if (isinf(res) && isfinite(x) && isfinite(y)) w32_set_errno(w, E_RANGE);
    return res;
}

/* The square root without the math library, whose version may be x87 code
 * (MinGW): translated code calls this one with the guest's x87 state in
 * the host's x87 (leaf_sse_names in win32.c). */
#if defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
static double sse_sqrt(double x) { __m128d v = _mm_set_sd(x); return _mm_cvtsd_f64(_mm_sqrt_sd(v, v)); }
#else
static double sse_sqrt(double x) { return sqrt(x); }
#endif

#define MATH1(name, expr) FN(m_##name) { double x; USE; x = a[0].d; r->d = check(w, (expr), x, 0); }
#define MATH2(name, expr) FN(m_##name) { double x, y; USE; x = a[0].d; y = a[1].d; r->d = check(w, (expr), x, y); }
MATH1(sin, sin(x))
MATH1(cos, cos(x))
MATH1(tan, tan(x))
MATH1(asin, asin(x))
MATH1(acos, acos(x))
MATH1(atan, atan(x))
MATH1(sinh, sinh(x))
MATH1(cosh, cosh(x))
MATH1(tanh, tanh(x))
MATH1(exp, exp(x))
MATH1(log, x == 0 ? -HUGE_VAL : log(x))
MATH1(log10, x == 0 ? -HUGE_VAL : log10(x))
MATH1(sqrt, sse_sqrt(x))
MATH1(floor, floor(x))
MATH1(ceil, ceil(x))
MATH1(fabs, fabs(x))
MATH1(logb, logb(x))
MATH2(atan2, atan2(x, y))
MATH2(pow, pow(x, y))
MATH2(fmod, fmod(x, y))
MATH2(hypot, hypot(x, y))
MATH2(copysign, copysign(x, y))
MATH2(nextafter, nextafter(x, y))

FN(m_chgsign) { USE; r->d = -a[0].d; }
FN(m_ldexp) { USE; r->d = check(w, ldexp(a[0].d, a[1].i), a[0].d, 0); }
FN(m_scalb) { USE; r->d = check(w, ldexp(a[0].d, a[1].i), a[0].d, 0); }
FN(m_frexp) { int e = 0; USE; r->d = frexp(a[0].d, &e); w32_wr32(w, a[1].p, (uint32_t)e); }
FN(m_modf)
{
    double ip = 0;
    uint8_t *q;
    USE;
    r->d = modf(a[0].d, &ip);
    q = w32_wr(w, a[1].p, 8);
    if (q) memcpy(q, &ip, 8);
}
FN(m_isnan) { USE; r->i = isnan(a[0].d) ? 1 : 0; }
FN(m_finite) { USE; r->i = isfinite(a[0].d) ? 1 : 0; }
/* _fpclass bits */
FN(m_fpclass)
{
    double d;
    uint64_t bits;
    int neg;
    USE;
    d = a[0].d;
    memcpy(&bits, &d, 8);
    neg = (int)(bits >> 63);
    if (isnan(d)) r->i = (bits & 0x0008000000000000ull) ? 0x0002 : 0x0001;
    else if (isinf(d)) r->i = neg ? 0x0004 : 0x0200;
    else if (d == 0) r->i = neg ? 0x0020 : 0x0040;
    else if (fpclassify(d) == FP_SUBNORMAL) r->i = neg ? 0x0010 : 0x0080;
    else r->i = neg ? 0x0008 : 0x0100;
}
FN(m_fabsf) { USE; r->f = fabsf(a[0].f); }

/* ---- _CI helpers: arguments on the x87 stack, result in st(0) ---------------------- */

static double pop_d(b32_cpu *c) { return f80_to_double(b32_fpu_pop80(c)); }
static void push_d(b32_cpu *c, double d)
{
    f80_env e;
    e.rc = F80_RN; e.pc = 64; e.exc = 0; e.fmt = 0;
    b32_fpu_push80(c, f80_from_double(&e, d));
}

#define CI1(name, expr) static void ci_##name(b32_cpu *c, void *u) { b32_win32 *w = (b32_win32 *)u; double x = pop_d(c); push_d(c, check(w, (expr), x, 0)); }
/* the first C argument was pushed first, so it is st(1) */
#define CI2(name, expr) static void ci_##name(b32_cpu *c, void *u) { b32_win32 *w = (b32_win32 *)u; double y = pop_d(c), x = pop_d(c); push_d(c, check(w, (expr), x, y)); }
CI1(sin, sin(x))
CI1(cos, cos(x))
CI1(tan, tan(x))
CI1(asin, asin(x))
CI1(acos, acos(x))
CI1(atan, atan(x))
CI1(sinh, sinh(x))
CI1(cosh, cosh(x))
CI1(tanh, tanh(x))
CI1(exp, exp(x))
CI1(log, x == 0 ? -HUGE_VAL : log(x))
CI1(log10, x == 0 ? -HUGE_VAL : log10(x))
CI1(sqrt, sqrt(x))
CI2(atan2, atan2(x, y))
CI2(pow, pow(x, y))
CI2(fmod, fmod(x, y))

/* _ftol: st(0) truncated to a 64-bit integer in edx:eax, popped. Out of
 * range gives 0x8000000000000000, as fistp does. */
static void ci_ftol(b32_cpu *c, void *u)
{
    f80_env e;
    int64_t v;
    (void)u;
    e.rc = F80_RZ; e.pc = 64; e.exc = 0; e.fmt = 0;
    v = f80_to_int(&e, b32_fpu_pop80(c), 64, 1);
    c->r[B32_EAX] = (uint32_t)(uint64_t)v;
    c->r[B32_EDX] = (uint32_t)((uint64_t)v >> 32);
}

/* ---- floating-point control ---------------------------------------------------------- */

/* msvcrt's abstract control word <-> the x87 control word */
static uint32_t abstract_cw(uint16_t cw)
{
    uint32_t a = 0;
    if (cw & 0x01) a |= 0x10;       /* _EM_INVALID */
    if (cw & 0x02) a |= 0x80000;    /* _EM_DENORMAL */
    if (cw & 0x04) a |= 0x08;       /* _EM_ZERODIVIDE */
    if (cw & 0x08) a |= 0x04;       /* _EM_OVERFLOW */
    if (cw & 0x10) a |= 0x02;       /* _EM_UNDERFLOW */
    if (cw & 0x20) a |= 0x01;       /* _EM_INEXACT */
    switch (cw & 0xC00) { case 0x400: a |= 0x100; break; case 0x800: a |= 0x200; break; case 0xC00: a |= 0x300; break; default: break; }
    switch (cw & 0x300) { case 0x000: a |= 0x20000; break; case 0x200: a |= 0x10000; break; default: break; }
    if (cw & 0x1000) a |= 0x40000;  /* _IC_AFFINE */
    return a;
}

static uint16_t x87_cw(uint32_t a)
{
    uint16_t cw = 0x40;    /* reserved bit 6 reads as 1 */
    if (a & 0x10) cw |= 0x01;
    if (a & 0x80000) cw |= 0x02;
    if (a & 0x08) cw |= 0x04;
    if (a & 0x04) cw |= 0x08;
    if (a & 0x02) cw |= 0x10;
    if (a & 0x01) cw |= 0x20;
    cw |= (uint16_t)((a & 0x300) << 2);
    switch (a & 0x30000) { case 0x20000: break; case 0x10000: cw |= 0x200; break; default: cw |= 0x300; break; }
    if (a & 0x40000) cw |= 0x1000;
    return cw;
}

static uint32_t set_control(b32_cpu *c, uint32_t nw, uint32_t mask)
{
    uint32_t cur = abstract_cw(c->fpu.cw), v = (cur & ~mask) | (nw & mask);
    uint32_t mx = c->mxcsr & ~0x7F80u;
    c->fpu.cw = x87_cw(v);
    /* SSE gets the same masks and rounding */
    if (v & 0x10) mx |= 0x80;
    if (v & 0x80000) mx |= 0x100;
    if (v & 0x08) mx |= 0x200;
    if (v & 0x04) mx |= 0x400;
    if (v & 0x02) mx |= 0x800;
    if (v & 0x01) mx |= 0x1000;
    mx |= (v & 0x300) << 5;
    c->mxcsr = mx;
    return v;
}

/* _controlfp leaves the denormal mask alone; _control87 does not */
FN(m_controlfp) { USE; r->u = set_control(p->cpu, a[0].u, a[1].u & ~0x80000u); }
FN(m_control87) { USE; r->u = set_control(p->cpu, a[0].u, a[1].u); }
FN(m_controlfp_s)
{
    uint32_t v;
    USE;
    v = set_control(p->cpu, a[1].u, a[2].u & ~0x80000u);
    if (a[0].p) w32_wr32(w, a[0].p, v);
    r->i = 0;
}

static uint32_t abstract_sw(b32_cpu *c)
{
    uint32_t s = (c->fpu.sw & 0x3F) | (c->mxcsr & 0x3F), a = 0;
    if (s & 0x01) a |= 0x10;
    if (s & 0x02) a |= 0x80000;
    if (s & 0x04) a |= 0x08;
    if (s & 0x08) a |= 0x04;
    if (s & 0x10) a |= 0x02;
    if (s & 0x20) a |= 0x01;
    return a;
}
FN(m_statusfp) { USE; r->u = abstract_sw(p->cpu); }
FN(m_clearfp)
{
    USE;
    r->u = abstract_sw(p->cpu);
    p->cpu->fpu.sw = (uint16_t)(p->cpu->fpu.sw & 0x7F00u);
    p->cpu->mxcsr &= ~0x3Fu;
}
FN(m_fpreset)
{
    USE;
    p->cpu->fpu.cw = 0x027F;
    p->cpu->fpu.sw = 0;
    p->cpu->fpu.top = 0;
    p->cpu->fpu.empty = 0xFF;
    p->cpu->mxcsr = 0x1F80;
}

/* ---- setjmp / longjmp ------------------------------------------------------------------- */

/* _JUMP_BUFFER: ebp ebx edi esi esp eip registration trylevel cookie ... */
static void sj_setjmp(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t sp = c->r[B32_ESP], buf = b32_hle_arg(c, 0), v[9];
    v[0] = c->r[B32_EBP];
    v[1] = c->r[B32_EBX];
    v[2] = c->r[B32_EDI];
    v[3] = c->r[B32_ESI];
    v[4] = sp + 4;                         /* esp after the return */
    v[5] = w32_rd32(w, sp);                /* the return address */
    b32_mem_read(c->mem, w->p->teb, &v[6], 4);
    v[7] = 0xFFFFFFFFu;
    v[8] = 0x56433230u;                    /* "VC20" */
    {
        uint8_t *q = w32_wr(w, buf, sizeof v);
        if (q) memcpy(q, v, sizeof v);
    }
    c->r[B32_EAX] = 0;
}

static void sj_longjmp(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t buf = b32_hle_arg(c, 0), val = b32_hle_arg(c, 1), v[7];
    uint8_t *q = w32_rd(w, buf, sizeof v);
    if (!q) return;
    memcpy(v, q, sizeof v);
    if (v[4] >= w->p->cur->call_floor) {
        b32_proc_error(w->p, "longjmp to a setjmp made outside the current host-to-guest call");
        b32_cpu_request_exit(c, B32_EXIT_HOST);
        return;
    }
    c->r[B32_EBP] = v[0];
    c->r[B32_EBX] = v[1];
    c->r[B32_EDI] = v[2];
    c->r[B32_ESI] = v[3];
    b32_mem_write(c->mem, w->p->teb, &v[6], 4);
    /* the thunk's ret pops this return address */
    c->r[B32_ESP] = v[4] - 4;
    if (!w32_wr(w, v[4] - 4, 4)) return;
    w32_wr32(w, v[4] - 4, v[5]);
    c->r[B32_EAX] = val ? val : 1;
}

/* ---- the table ------------------------------------------------------------------------------ */

#define C B32_CDECL
static const w32_export math[] = {
    { "sin", "d(d)", C, m_sin }, { "cos", "d(d)", C, m_cos }, { "tan", "d(d)", C, m_tan },
    { "asin", "d(d)", C, m_asin }, { "acos", "d(d)", C, m_acos }, { "atan", "d(d)", C, m_atan },
    { "sinh", "d(d)", C, m_sinh }, { "cosh", "d(d)", C, m_cosh }, { "tanh", "d(d)", C, m_tanh },
    { "exp", "d(d)", C, m_exp }, { "log", "d(d)", C, m_log }, { "log10", "d(d)", C, m_log10 },
    { "sqrt", "d(d)", C, m_sqrt }, { "floor", "d(d)", C, m_floor }, { "ceil", "d(d)", C, m_ceil },
    { "fabs", "d(d)", C, m_fabs }, { "_logb", "d(d)", C, m_logb },
    { "atan2", "d(dd)", C, m_atan2 }, { "pow", "d(dd)", C, m_pow }, { "fmod", "d(dd)", C, m_fmod },
    { "_hypot", "d(dd)", C, m_hypot }, { "hypot", "d(dd)", C, m_hypot }, { "_copysign", "d(dd)", C, m_copysign },
    { "_nextafter", "d(dd)", C, m_nextafter }, { "_chgsign", "d(d)", C, m_chgsign },
    { "ldexp", "d(di)", C, m_ldexp }, { "_scalb", "d(di)", C, m_scalb },
    { "frexp", "d(dp)", C, m_frexp }, { "modf", "d(dp)", C, m_modf },
    { "_isnan", "i(d)", C, m_isnan }, { "_finite", "i(d)", C, m_finite }, { "_fpclass", "i(d)", C, m_fpclass },
    { "fabsf", "f(f)", C, m_fabsf },
    { "_controlfp", "u(uu)", C, m_controlfp }, { "_control87", "u(uu)", C, m_control87 },
    { "_controlfp_s", "i(puu)", C, m_controlfp_s },
    { "_statusfp", "u()", C, m_statusfp }, { "_clearfp", "u()", C, m_clearfp }, { "_fpreset", "v()", C, m_fpreset },
};
#undef C

static const w32_raw raw[] = {
    { "_CIsin", ci_sin },
    { "_CIcos", ci_cos },
    { "_CItan", ci_tan },
    { "_CIasin", ci_asin },
    { "_CIacos", ci_acos },
    { "_CIatan", ci_atan },
    { "_CIsinh", ci_sinh },
    { "_CIcosh", ci_cosh },
    { "_CItanh", ci_tanh },
    { "_CIexp", ci_exp },
    { "_CIlog", ci_log },
    { "_CIlog10", ci_log10 },
    { "_CIsqrt", ci_sqrt },
    { "_CIatan2", ci_atan2 },
    { "_CIpow", ci_pow },
    { "_CIfmod", ci_fmod },
    { "_ftol", ci_ftol },
    { "_ftol2", ci_ftol },
    { "_ftol2_sse", ci_ftol },
    { "_setjmp", sj_setjmp },
    { "_setjmp3", sj_setjmp },
    { "setjmp", sj_setjmp },
    { "longjmp", sj_longjmp }
};

void w32_math_register(b32_win32 *w, const char *dll)
{
    w32_register(w, dll, math, sizeof math / sizeof math[0]);
    w32_register_raw(w, dll, raw, sizeof raw / sizeof raw[0]);
}
