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

/* The host's math functions. On a MinGW host the compiler's own library
 * (libmingwex) is largely x87 code, which costs every call the save and
 * restore of the guest's x87 environment (leaf kind 3 in win32.c). There
 * the Windows C runtime's functions are called instead, through the import
 * table: SSE code, as on an MSVC host, and what a guest that imports them
 * from msvcrt.dll means anyway. w32_math_keeps_x87 tells win32.c which of
 * them really leave the x87 alone. */
#if defined(__MINGW32__) && defined(__x86_64__)
#define B32_CRT_MATH 1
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
extern double (*__imp_floor)(double);
extern double (*__imp_ceil)(double);
extern double (*__imp_atan2)(double, double);
extern double (*__imp_pow)(double, double);
extern double (*__imp_fmod)(double, double);
extern double (*__imp__hypot)(double, double);
extern double (*__imp_ldexp)(double, int);
extern double (*__imp_frexp)(double, int *);
extern double (*__imp_modf)(double, double *);
#define h_sin (*__imp_sin)
#define h_cos (*__imp_cos)
#define h_tan (*__imp_tan)
#define h_asin (*__imp_asin)
#define h_acos (*__imp_acos)
#define h_atan (*__imp_atan)
#define h_sinh (*__imp_sinh)
#define h_cosh (*__imp_cosh)
#define h_tanh (*__imp_tanh)
#define h_exp (*__imp_exp)
#define h_log (*__imp_log)
#define h_log10 (*__imp_log10)
#define h_floor (*__imp_floor)
#define h_ceil (*__imp_ceil)
#define h_atan2 (*__imp_atan2)
#define h_pow (*__imp_pow)
#define h_fmod (*__imp_fmod)
#define h_hypot (*__imp__hypot)
#define h_ldexp (*__imp_ldexp)
#define h_frexp (*__imp_frexp)
#define h_modf (*__imp_modf)

/* Calls host function `name` with the x87 register stack full, as
 * translated code may: 1 when the eight values, the stack top and the
 * status word's error bits come back untouched. */
static int x87_kept(const char *name)
{
    static const double arg[] = { 0.5, -3.25, 0.0, 1.0, 1e-310, 1e300, 123456.789, -1e-5, 30.0 };
    double in[8], out[8];
    volatile double sink = 0;
    uint16_t cw = 0, sw = 0;
    int e = 0;
    size_t i, k, n = sizeof arg / sizeof arg[0];
    for (i = 0; i < 8; i++) in[i] = 1.5 + (double)i;
    __asm__ volatile("fnstcw %0" : "=m"(cw));
    __asm__ volatile("fninit");
    for (i = 0; i < 8; i++) __asm__ volatile("fldl %0" : : "m"(in[i]));
    for (i = 0; i < n; i++) {
        double x = arg[i], y = arg[(i + 4) % n], ip = 0;
        if (!strcmp(name, "sin")) sink += h_sin(x);
        else if (!strcmp(name, "cos")) sink += h_cos(x);
        else if (!strcmp(name, "tan")) sink += h_tan(x);
        else if (!strcmp(name, "asin")) sink += h_asin(x);
        else if (!strcmp(name, "acos")) sink += h_acos(x);
        else if (!strcmp(name, "atan")) sink += h_atan(x);
        else if (!strcmp(name, "sinh")) sink += h_sinh(x);
        else if (!strcmp(name, "cosh")) sink += h_cosh(x);
        else if (!strcmp(name, "tanh")) sink += h_tanh(x);
        else if (!strcmp(name, "exp")) sink += h_exp(x);
        else if (!strcmp(name, "log")) sink += h_log(x);
        else if (!strcmp(name, "log10")) sink += h_log10(x);
        else if (!strcmp(name, "floor")) sink += h_floor(x);
        else if (!strcmp(name, "ceil")) sink += h_ceil(x);
        else if (!strcmp(name, "atan2")) sink += h_atan2(x, y);
        else if (!strcmp(name, "pow")) sink += h_pow(x, y);
        else if (!strcmp(name, "fmod")) sink += h_fmod(x, y);
        else if (!strcmp(name, "_hypot") || !strcmp(name, "hypot")) sink += h_hypot(x, y);
        else if (!strcmp(name, "ldexp")) for (k = 0; k < 3; k++) sink += h_ldexp(x, (int)k * 700 - 700);
        else if (!strcmp(name, "frexp")) sink += h_frexp(x, &e);
        else if (!strcmp(name, "modf")) sink += h_modf(x, &ip);
        else break;
    }
    __asm__ volatile("fnstsw %0" : "=m"(sw));
    for (i = 8; i-- > 0; ) __asm__ volatile("fstpl %0" : "=m"(out[i]));
    __asm__ volatile("fninit");
    __asm__ volatile("fldcw %0" : : "m"(cw));
    (void)sink;
    return !(sw & 0x0041) && ((sw >> 11) & 7) == 0 && !memcmp(in, out, sizeof in);
}

int w32_math_keeps_x87(const char *name)
{
    static const char *const names[] = {
        "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "log", "log10",
        "floor", "ceil", "atan2", "pow", "fmod", "_hypot", "hypot", "ldexp", "frexp", "modf"
    };
    size_t i;
    for (i = 0; i < sizeof names / sizeof names[0]; i++)
        if (!strcmp(names[i], name)) return x87_kept(name);
    return 0;
}
#else
#define h_sin sin
#define h_cos cos
#define h_tan tan
#define h_asin asin
#define h_acos acos
#define h_atan atan
#define h_sinh sinh
#define h_cosh cosh
#define h_tanh tanh
#define h_exp exp
#define h_log log
#define h_log10 log10
#define h_floor floor
#define h_ceil ceil
#define h_atan2 atan2
#define h_pow pow
#define h_fmod fmod
#define h_hypot hypot
#define h_ldexp ldexp
#define h_frexp frexp
#define h_modf modf
#endif

#define MATH1(name, expr) FN(m_##name) { double x; USE; x = a[0].d; r->d = check(w, (expr), x, 0); }
#define MATH2(name, expr) FN(m_##name) { double x, y; USE; x = a[0].d; y = a[1].d; r->d = check(w, (expr), x, y); }
MATH1(sin, h_sin(x))
MATH1(cos, h_cos(x))
MATH1(tan, h_tan(x))
MATH1(asin, h_asin(x))
MATH1(acos, h_acos(x))
MATH1(atan, h_atan(x))
MATH1(sinh, h_sinh(x))
MATH1(cosh, h_cosh(x))
MATH1(tanh, h_tanh(x))
MATH1(exp, h_exp(x))
MATH1(log, x == 0 ? -HUGE_VAL : h_log(x))
MATH1(log10, x == 0 ? -HUGE_VAL : h_log10(x))
MATH1(sqrt, sse_sqrt(x))
MATH1(floor, h_floor(x))
MATH1(ceil, h_ceil(x))
MATH1(fabs, fabs(x))
MATH1(logb, logb(x))
MATH2(atan2, h_atan2(x, y))
MATH2(pow, h_pow(x, y))
MATH2(fmod, h_fmod(x, y))
MATH2(hypot, h_hypot(x, y))
MATH2(copysign, copysign(x, y))
MATH2(nextafter, nextafter(x, y))

FN(m_chgsign) { USE; r->d = -a[0].d; }
FN(m_ldexp) { USE; r->d = check(w, h_ldexp(a[0].d, a[1].i), a[0].d, 0); }
FN(m_scalb) { USE; r->d = check(w, ldexp(a[0].d, a[1].i), a[0].d, 0); }
FN(m_frexp) { int e = 0; USE; r->d = h_frexp(a[0].d, &e); w32_wr32(w, a[1].p, (uint32_t)e); }
FN(m_modf)
{
    double ip = 0;
    uint8_t *q;
    USE;
    r->d = h_modf(a[0].d, &ip);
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
CI1(sin, h_sin(x))
CI1(cos, h_cos(x))
CI1(tan, h_tan(x))
CI1(asin, h_asin(x))
CI1(acos, h_acos(x))
CI1(atan, h_atan(x))
CI1(sinh, h_sinh(x))
CI1(cosh, h_cosh(x))
CI1(tanh, h_tanh(x))
CI1(exp, h_exp(x))
CI1(log, x == 0 ? -HUGE_VAL : h_log(x))
CI1(log10, x == 0 ? -HUGE_VAL : h_log10(x))
CI1(sqrt, sse_sqrt(x))
CI2(atan2, h_atan2(x, y))
CI2(pow, h_pow(x, y))
CI2(fmod, h_fmod(x, y))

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
