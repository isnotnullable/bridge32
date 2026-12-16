/*
 * x87 floating point instructions.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the Intel SDM (volume 1 chapter 8, volume 2 instruction
 * pages) and the opcode map in volume 2 appendix A. All arithmetic goes
 * through the software extended-precision code in f80.c, so results do
 * not depend on the host's floating point. Exceptions are reported the
 * masked way (a default result and a status flag); an unmasked exception
 * sets ES, and the next waiting x87 instruction stops the run with
 * B32_EXIT_FPU, which is where real hardware raises #MF.
 *
 * Operands are read before any state changes, so a page fault in an x87
 * instruction leaves the FPU as it was.
 */
#include "ops.h"
#include "jit.h"

#include <math.h>

#define FPU (&c->fpu)

enum {
    SW_IE = 0x0001, SW_DE = 0x0002, SW_ZE = 0x0004, SW_OE = 0x0008, SW_UE = 0x0010, SW_PE = 0x0020,
    SW_SF = 0x0040, SW_ES = 0x0080, SW_C0 = 0x0100, SW_C1 = 0x0200, SW_C2 = 0x0400, SW_C3 = 0x4000,
    SW_B = 0x8000, SW_EXC = 0x003F, SW_CC = SW_C0 | SW_C1 | SW_C2 | SW_C3
};

static const b32_f80 F_ONE = { 0x8000000000000000ull, 0x3FFF };

/* ---- state --------------------------------------------------------------- */

/* finit: the registers keep their contents, only the tags say empty */
static void fpu_init(b32_cpu *c)
{
    FPU->cw = 0x037F;
    FPU->sw = 0;
    FPU->top = 0;
    FPU->empty = 0xFF;
    FPU->fop = 0;
    FPU->fip = FPU->fdp = 0;
}

void b32_fpu_reset(b32_cpu *c)
{
    memset(&c->fpu, 0, sizeof c->fpu);
    fpu_init(c);
}

B32_INLINE unsigned phys(const b32_cpu *c, unsigned i) { return (FPU->top + i) & 7; }
B32_INLINE int is_empty(const b32_cpu *c, unsigned i) { return (FPU->empty >> phys(c, i)) & 1; }
B32_INLINE b32_f80 st(const b32_cpu *c, unsigned i) { return FPU->st[phys(c, i)]; }
B32_INLINE void set_st(b32_cpu *c, unsigned i, b32_f80 v)
{
    unsigned p = phys(c, i);
    FPU->st[p] = v;
    FPU->empty &= (uint8_t)~(1u << p);
}
B32_INLINE void pop(b32_cpu *c)
{
    FPU->empty |= (uint8_t)(1u << FPU->top);
    FPU->top = (uint8_t)((FPU->top + 1) & 7);
}

static unsigned pc_bits(uint16_t cw)
{
    switch ((cw >> 8) & 3) {
    case 0: return 24;
    case 2: return 53;
    default: return 64;
    }
}

/* Starts an x87 operation: checks for a pending error (#MF), records the
 * instruction for fstenv, and prepares the rounding environment. */
/* The control word as the x87 keeps it: bit 6 reads as 1, and bits 7 and
 * 13 to 15 do not exist (fldcw FFFFh, fnstcw gives 1F7Fh on real CPUs). */
#define CW_LOAD(v) ((uint16_t)(((v) & 0x1F3Fu) | 0x40u))

static void begin(b32_cpu *c, const b32_insn *in, f80_env *e)
{
    if (B32_UNLIKELY(FPU->sw & SW_ES)) b32_raise(c, B32_EXIT_FPU);
    FPU->fip = in->addr;
    if (!c->x87_ptr_fault || (FPU->cw & 0x3F) != 0x3F) {
        FPU->fop = (uint16_t)in->imm2;
        if (in->mem) FPU->fdp = b32_ea(c, in) - c->seg_base[in->seg];
    }
    e->rc = (FPU->cw >> 10) & 3;
    e->pc = pc_bits(FPU->cw);
    e->exc = 0;
    e->fmt = 0;
}

/* Folds exceptions into the status word. C1 takes the round-up bit unless
 * keep_c1 is set. Returns 1 when an unmasked IE, DE or ZE means the
 * destination must not be written. */
static int finish(b32_cpu *c, f80_env *e, int keep_c1)
{
    unsigned exc, unmasked;
    if (e->exc & (F80_IE | F80_ZE)) e->exc &= ~(unsigned)F80_DE;
    exc = e->exc & SW_EXC;
    unmasked = exc & ~FPU->cw & SW_EXC;
    FPU->sw |= (uint16_t)exc;
    if (!keep_c1) FPU->sw = (uint16_t)((FPU->sw & ~SW_C1) | ((e->exc & F80_C1) ? SW_C1 : 0));
    if (unmasked) {
        FPU->sw |= SW_ES | SW_B;
        return (unmasked & (SW_IE | SW_DE | SW_ZE)) != 0;
    }
    return 0;
}

/* Stack faults. Underflow: reading an empty register. Overflow: pushing
 * onto a full register. Both raise IE with SF; C1 tells them apart. */
static int stack_underflow(b32_cpu *c)
{
    FPU->sw = (uint16_t)((FPU->sw | SW_IE | SW_SF) & ~SW_C1);
    if (!(FPU->cw & SW_IE)) { FPU->sw |= SW_ES | SW_B; return 1; }
    return 0;
}

static int stack_overflow(b32_cpu *c)
{
    FPU->sw |= SW_IE | SW_SF | SW_C1;
    if (!(FPU->cw & SW_IE)) { FPU->sw |= SW_ES | SW_B; return 1; }
    return 0;
}

/* Pushes v. Returns 0 if a stack overflow stopped it (unmasked). */
static int push(b32_cpu *c, b32_f80 v)
{
    unsigned t = (FPU->top - 1) & 7;
    if (!((FPU->empty >> t) & 1)) {
        if (stack_overflow(c)) return 0;
        v = f80_indefinite;
    }
    FPU->top = (uint8_t)t;
    FPU->st[t] = v;
    FPU->empty &= (uint8_t)~(1u << t);
    return 1;
}

static void set_cc(b32_cpu *c, unsigned cc)
{
    FPU->sw = (uint16_t)((FPU->sw & ~SW_CC) | cc);
}

/* ---- memory operands ------------------------------------------------------ */

enum { MF32 = 0, MI32 = 1, MF64 = 2, MI16 = 3 };   /* by opcode bits 2:1 of D8/DA/DC/DE */

static int is_nan_class(int k) { return k == F80_QNAN || k == F80_SNAN || k == F80_UNSUPPORTED; }

static b32_f80 load_mem(b32_cpu *c, const b32_insn *in, unsigned kind, f80_env *e)
{
    uint32_t a = b32_ea(c, in);
    f80_env e2 = *e;
    b32_f80 v;
    int snan;
    e2.exc = 0;
    switch (kind) {
    case MF32: {
        uint32_t x = b32_rd32(c, a);
        v = f80_from_f32(&e2, x);
        snan = (x & 0x7F800000u) == 0x7F800000u && (x & 0x7FFFFFu) && !(x & 0x400000u);
        break;
    }
    case MF64: {
        uint64_t x = b32_rd64(c, a);
        v = f80_from_f64(&e2, x);
        snan = (x & 0x7FF0000000000000ull) == 0x7FF0000000000000ull &&
               (x & 0xFFFFFFFFFFFFFull) && !(x & 0x8000000000000ull);
        break;
    }
    case MI32: return f80_from_i64((int32_t)b32_rd32(c, a));
    default:   return f80_from_i64((int16_t)b32_rd16(c, a));
    }
    /* An SNaN operand stays signalling here: the operation raises IE, and
     * it takes part in picking the NaN result as an SNaN. */
    if (snan) {
        v.m &= ~0x4000000000000000ull;
        e2.exc &= ~(unsigned)F80_IE;
    }
    e->exc |= e2.exc;
    return v;
}

static b32_f80 rd80(b32_cpu *c, uint32_t a)
{
    b32_f80 v;
    b32_probe_read(c, a, 10);
    v.m = b32_rd64(c, a);
    v.se = (uint16_t)b32_rd16(c, a + 8);
    return v;
}

static void wr80(b32_cpu *c, uint32_t a, b32_f80 v)
{
    b32_probe_write(c, a, 10);
    b32_wr64(c, a, v.m);
    b32_wr16(c, a + 8, v.se);
}

/* ---- arithmetic ------------------------------------------------------------ */

#if B32_HOST_X87
/*
 * The host's own x87 for + - * /: the same unit the guest code was written
 * for, so results, C1 and the flags are the hardware's. Used only while
 * the guest masks every exception (an unmasked one must not reach the
 * host, and is detected differently).
 */
#if !B32_HOST_X87_ASM
static unsigned b32_x87_fnstcw(void) { uint16_t v; __asm__ volatile("fnstcw %0" : "=m"(v)); return v; }
static void b32_x87_fldcw(unsigned cw) { uint16_t v = (uint16_t)cw; __asm__ volatile("fldcw %0" : : "m"(v)); }
static unsigned b32_x87_fnstsw(void) { uint16_t v; __asm__ volatile("fnstsw %0" : "=m"(v)); return v; }
static void b32_x87_fnclex(void) { __asm__ volatile("fnclex"); }
#endif

static b32_f80 host_arith(b32_cpu *c, f80_env *e, unsigned op, b32_f80 a, b32_f80 b, uint16_t cw)
{
    b32_f80 r;
    uint16_t cur, sw;
    r.se = 0;
    /* fldcw is slow: the guest's control word stays loaded until the run
     * ends (b32_cpu_run puts the host's back) */
    cur = (uint16_t)b32_x87_fnstcw();
    if (cur != cw) {
        if (!c->host_cw_saved) { c->host_cw = cur; c->host_cw_saved = 1; }
        b32_x87_fldcw(cw);
    }
    /* fnclex is slow too. The host's sticky flags only need clearing when
     * they hold one the guest's status word lacks, or IE or ZE (which would
     * hide this operation's DE); otherwise what is left over is already in
     * the guest's status word. */
    sw = (uint16_t)b32_x87_fnstsw();
    if (sw & (~c->fpu.sw | 0x05u) & 0x3Fu) b32_x87_fnclex();
#if B32_HOST_X87_ASM
    b32_x87_op(op, &a, &b, &r, &sw);
#else
    switch (op) {
    case 0: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\t"
                             "fadd %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                             : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    case 1: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\t"
                             "fmul %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                             : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    case 4: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\t"
                             "fsub %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                             : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    case 5: __asm__ volatile("fldt %[a]\n\tfldt %[b]\n\t"
                             "fsub %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                             : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    case 6: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\t"
                             "fdiv %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                             : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    default: __asm__ volatile("fldt %[a]\n\tfldt %[b]\n\t"
                              "fdiv %%st(1), %%st\n\tfnstsw %[sw]\n\tfstpt %[r]\n\tfstp %%st(0)"
                              : [r] "=m"(r), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    }
#endif
    e->exc |= (sw & 0x3Fu) | ((sw & 0x200u) ? (unsigned)F80_C1 : 0u);
    return r;
}
#endif

#if B32_HOST_X87
/*
 * The transcendentals on the host's x87 as well, while the guest masks
 * every exception: the hardware's own results, to the last bit and with
 * its C1, as translated code gets when it runs them inline. The software
 * versions below compute in double precision and are close, not exact,
 * so a DLL's results would otherwise depend on whether a block ran
 * translated or not. Only finite, nonzero operands come here (and for
 * sin, cos and tan only those in range); the special cases stay with the
 * software, which matches the hardware for them.
 */
enum { HT_SIN, HT_COS, HT_SINCOS, HT_PTAN, HT_PATAN, HT_YL2X, HT_YL2XP1, HT_F2XM1 };

static int host_trans_ok(b32_cpu *c) { return !c->soft_fp && (FPU->cw & 0x3F) == 0x3F; }

static void host_trans(b32_cpu *c, f80_env *e, unsigned op, b32_f80 a, b32_f80 b, b32_f80 *r0, b32_f80 *r1)
{
    uint16_t cur, sw, cw = FPU->cw;
    b32_f80 x0, x1;
    x0.se = x1.se = 0;
    x0.m = x1.m = 0;
    cur = (uint16_t)b32_x87_fnstcw();
    if (cur != cw) {
        if (!c->host_cw_saved) { c->host_cw = cur; c->host_cw_saved = 1; }
        b32_x87_fldcw(cw);
    }
    b32_x87_fnclex();
#if B32_HOST_X87_ASM
    b32_x87_trans(op, &a, &b, &x0, &x1, &sw);
#else
    switch (op) {
    case HT_SIN: __asm__ volatile("fldt %[a]\n\tfsin\n\tfnstsw %[sw]\n\tfstpt %[r]"
                                  : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a) : "st"); break;
    case HT_COS: __asm__ volatile("fldt %[a]\n\tfcos\n\tfnstsw %[sw]\n\tfstpt %[r]"
                                  : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a) : "st"); break;
    case HT_F2XM1: __asm__ volatile("fldt %[a]\n\tf2xm1\n\tfnstsw %[sw]\n\tfstpt %[r]"
                                    : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a) : "st"); break;
    case HT_SINCOS: __asm__ volatile("fldt %[a]\n\tfsincos\n\tfnstsw %[sw]\n\tfstpt %[r1]\n\tfstpt %[r0]"
                                     : [r0] "=m"(x0), [r1] "=m"(x1), [sw] "=m"(sw) : [a] "m"(a) : "st", "st(1)"); break;
    case HT_PTAN: __asm__ volatile("fldt %[a]\n\tfptan\n\tfnstsw %[sw]\n\tfstpt %[r1]\n\tfstpt %[r0]"
                                   : [r0] "=m"(x0), [r1] "=m"(x1), [sw] "=m"(sw) : [a] "m"(a) : "st", "st(1)"); break;
    case HT_PATAN: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\tfpatan\n\tfnstsw %[sw]\n\tfstpt %[r]"
                                    : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    case HT_YL2X: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\tfyl2x\n\tfnstsw %[sw]\n\tfstpt %[r]"
                                   : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    default: __asm__ volatile("fldt %[b]\n\tfldt %[a]\n\tfyl2xp1\n\tfnstsw %[sw]\n\tfstpt %[r]"
                              : [r] "=m"(x0), [sw] "=m"(sw) : [a] "m"(a), [b] "m"(b) : "st", "st(1)"); break;
    }
#endif
    e->exc |= (sw & 0x3Fu) | ((sw & 0x200u) ? (unsigned)F80_C1 : 0u);
    *r0 = x0;
    if (r1) *r1 = x1;
}
/* finite and not zero */
static int host_trans_arg(b32_f80 x)
{
    int k = f80_class(x);
    return k == F80_NORMAL || k == F80_DENORMAL;
}
#endif

/* op: 0 add 1 mul 2 com 3 comp 4 sub 5 subr 6 div 7 divr */
static b32_f80 arith_soft(f80_env *e, unsigned op, b32_f80 a, b32_f80 b)
{
    switch (op) {
    case 0: return f80_add(e, a, b);
    case 1: return f80_mul(e, a, b);
    case 4: return f80_sub(e, a, b);
    case 5: return f80_sub(e, b, a);
    case 6: return f80_div(e, a, b);
    default: return f80_div(e, b, a);
    }
}

#if B32_HOST_X87
#define arith(e, op, a, b) ((!c->soft_fp && (FPU->cw & 0x3F) == 0x3F) ? host_arith(c, e, op, a, b, FPU->cw) \
                                                                      : arith_soft(e, op, a, b))
#else
#define arith(e, op, a, b) arith_soft(e, op, a, b)
#endif

static void compare_cc(b32_cpu *c, int rel)
{
    static const unsigned cc[4] = { SW_C0, SW_C3, 0, SW_C3 | SW_C2 | SW_C0 };
    set_cc(c, rel < 0 ? cc[0] : rel == 0 ? cc[1] : rel == 1 ? cc[2] : cc[3]);
}

/* st0 op m32fp / m64fp / m32int / m16int. in->op: operation, in->imm: kind */
static void x_arith_mem(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 src, r;
    unsigned op = in->op;
    begin(c, in, &e);
    src = load_mem(c, in, in->imm, &e);
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        if (op == 2 || op == 3) { set_cc(c, SW_C3 | SW_C2 | SW_C0); if (op == 3) pop(c); return; }
        set_st(c, 0, f80_indefinite);
        return;
    }
    /* a NaN in st0 hides the denormal operand exception of the load */
    if (is_nan_class(f80_class(st(c, 0)))) e.exc &= ~(unsigned)F80_DE;
    if (op == 2 || op == 3) {
        int rel = f80_compare(&e, st(c, 0), src, 0);
        finish(c, &e, 1);
        compare_cc(c, rel);
        if (op == 3) pop(c);
        return;
    }
    r = arith(&e, op, st(c, 0), src);
    if (!finish(c, &e, 0)) set_st(c, 0, r);
}

/* Register forms. in->op: operation; in->rm: i; in->imm bit 0: the
 * destination is st(i) (else st0); bit 1: pop afterwards. */
static void x_arith_reg(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    unsigned op = in->op, i = in->rm, to_i = in->imm & 1, popit = (in->imm >> 1) & 1;
    b32_f80 r;
    begin(c, in, &e);
    if (is_empty(c, 0) || is_empty(c, i)) {
        if (stack_underflow(c)) return;
        if (op == 2 || op == 3) set_cc(c, SW_C3 | SW_C2 | SW_C0);
        else set_st(c, to_i ? i : 0, f80_indefinite);
        if (popit || op == 3) pop(c);
        return;
    }
    if (op == 2 || op == 3) {
        int rel = f80_compare(&e, st(c, 0), st(c, i), 0);
        finish(c, &e, 1);
        compare_cc(c, rel);
        if (popit || op == 3) pop(c);
        return;
    }
    /* for the st(i) destination forms the operand order is st(i) op st0 */
    if (to_i) r = arith(&e, op, st(c, i), st(c, 0));
    else r = arith(&e, op, st(c, 0), st(c, i));
    if (finish(c, &e, 0)) return;
    set_st(c, to_i ? i : 0, r);
    if (popit) pop(c);
}

/* fcompp, fucom, fucomp, fucompp: in->op bit 0 unordered compare, in->imm
 * number of pops, in->rm = i */
static void x_fcom_misc(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    unsigned i = in->rm, n = in->imm;
    begin(c, in, &e);
    if (is_empty(c, 0) || is_empty(c, i)) {
        if (stack_underflow(c)) return;
        set_cc(c, SW_C3 | SW_C2 | SW_C0);
    } else {
        int rel = f80_compare(&e, st(c, 0), st(c, i), in->op & 1);
        if (finish(c, &e, 1)) return;
        compare_cc(c, rel);
    }
    while (n--) pop(c);
}

/* fcomi, fcomip, fucomi, fucomip: in->op bit 0 unordered, in->imm pop */
static void x_fcomi(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    unsigned i = in->rm;
    int rel;
    begin(c, in, &e);
    if (is_empty(c, 0) || is_empty(c, i)) {
        if (stack_underflow(c)) return;
        rel = 2;
    } else {
        rel = f80_compare(&e, st(c, 0), st(c, i), in->op & 1);
        if (finish(c, &e, 1)) return;
    }
    b32_set_status(c, rel < 0 ? B32_FLAG_CF : rel == 0 ? B32_FLAG_ZF :
                      rel == 1 ? 0 : (B32_FLAG_ZF | B32_FLAG_PF | B32_FLAG_CF));
    if (in->imm) pop(c);
}

/* ---- loads and stores ------------------------------------------------------- */

/* fld m32/m64/m80, fild m16/m32/m64. in->imm: 0 f32 1 f64 2 f80 3 i16 4 i32 5 i64 6 bcd */
static void x_fld_mem(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 v;
    uint32_t a;
    begin(c, in, &e);
    a = b32_ea(c, in);
    switch (in->imm) {
    case 0: v = f80_from_f32(&e, b32_rd32(c, a)); break;
    case 1: v = f80_from_f64(&e, b32_rd64(c, a)); break;
    case 2: v = rd80(c, a); break;
    case 3: v = f80_from_i64((int16_t)b32_rd16(c, a)); break;
    case 4: v = f80_from_i64((int32_t)b32_rd32(c, a)); break;
    case 5: v = f80_from_i64((int64_t)b32_rd64(c, a)); break;
    default: {
        uint8_t bcd[10];
        b32_probe_read(c, a, 10);
        { int k; for (k = 0; k < 10; k++) bcd[k] = (uint8_t)b32_rd8(c, a + (uint32_t)k); }
        v = f80_from_bcd(bcd);
        break;
    }
    }
    if (!is_empty(c, 7)) {
        if (stack_overflow(c)) return;
        e.exc &= ~(unsigned)(F80_IE | F80_DE);
        v = f80_indefinite;
    }
    if (finish(c, &e, 0)) return;
    push(c, v);
}

static void x_fld_st(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 v;
    begin(c, in, &e);
    if (is_empty(c, in->rm)) {
        /* the hardware reports the underflow alone, even when the push
         * would also overflow: C1 stays clear */
        unsigned t = (FPU->top - 1) & 7;
        if (stack_underflow(c)) return;
        FPU->top = (uint8_t)t;
        FPU->st[t] = f80_indefinite;
        FPU->empty &= (uint8_t)~(1u << t);
        return;
    }
    v = st(c, in->rm);
    FPU->sw &= (uint16_t)~SW_C1;
    push(c, v);
}

/* fst/fstp to memory. in->imm: 0 f32 1 f64 2 f80; in->op: pop */
static void x_fst_mem(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    uint32_t a;
    b32_f80 v;
    begin(c, in, &e);
    a = b32_ea(c, in);
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        v = f80_indefinite;
    } else v = st(c, 0);
    switch (in->imm) {
    case 0: {
        uint32_t r = f80_to_f32(&e, v);
        b32_probe_write(c, a, 4);
        if (finish(c, &e, 0)) return;
        b32_wr32(c, a, r);
        break;
    }
    case 1: {
        uint64_t r = f80_to_f64(&e, v);
        b32_probe_write(c, a, 8);
        if (finish(c, &e, 0)) return;
        b32_wr64(c, a, r);
        break;
    }
    default:
        wr80(c, a, v);
        FPU->sw &= (uint16_t)~SW_C1;
        break;
    }
    if (in->op) pop(c);
}

/* fist/fistp/fisttp. in->imm: bits (16, 32, 64); in->op bit 0 pop, bit 1 truncate */
static void x_fist(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    uint32_t a;
    int64_t v;
    unsigned bits = in->imm;
    begin(c, in, &e);
    a = b32_ea(c, in);
    b32_probe_write(c, a, bits / 8);
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        v = -(int64_t)(1ull << (bits - 2)) * 2;
    } else {
        v = f80_to_int(&e, st(c, 0), bits, (in->op >> 1) & 1);
        if (finish(c, &e, 0)) return;
    }
    if (bits == 16) b32_wr16(c, a, (uint32_t)v);
    else if (bits == 32) b32_wr32(c, a, (uint32_t)v);
    else b32_wr64(c, a, (uint64_t)v);
    if (in->op & 1) pop(c);
}

static void x_fbstp(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    uint32_t a;
    uint8_t bcd[10];
    int k;
    begin(c, in, &e);
    a = b32_ea(c, in);
    b32_probe_write(c, a, 10);
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        memset(bcd, 0, sizeof bcd);
        bcd[7] = 0xC0; bcd[8] = 0xFF; bcd[9] = 0xFF;
    } else {
        f80_to_bcd(&e, st(c, 0), bcd);
        if (finish(c, &e, 0)) return;
    }
    for (k = 0; k < 10; k++) b32_wr8(c, a + (uint32_t)k, bcd[k]);
    pop(c);
}

/* fst/fstp st(i). in->op: pop */
static void x_fst_st(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    begin(c, in, &e);
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        set_st(c, in->rm, f80_indefinite);
    } else set_st(c, in->rm, st(c, 0));
    FPU->sw &= (uint16_t)~SW_C1;
    if (in->op) pop(c);
}

static void x_fxch(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    unsigned i = in->rm;
    b32_f80 a, b;
    begin(c, in, &e);
    if (is_empty(c, 0) || is_empty(c, i)) {
        if (stack_underflow(c)) return;
        if (is_empty(c, 0)) set_st(c, 0, f80_indefinite);
        if (is_empty(c, i)) set_st(c, i, f80_indefinite);
    } else FPU->sw &= (uint16_t)~SW_C1;
    a = st(c, 0); b = st(c, i);
    set_st(c, 0, b);
    set_st(c, i, a);
}

/* fcmovcc: in->op is the x86 condition code */
static void x_fcmov(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    begin(c, in, &e);
    if (is_empty(c, 0) || is_empty(c, in->rm)) {
        if (stack_underflow(c)) return;
        set_st(c, 0, f80_indefinite);
        return;
    }
    if (b32_cond(c, in->op)) set_st(c, 0, st(c, in->rm));
}

/* fld1 fldl2t fldl2e fldpi fldlg2 fldln2 fldz: in->op 0..6 */
static void x_fldconst(b32_cpu *c, const b32_insn *in)
{
    /* 64-bit significands rounded to nearest, and whether the next bits
     * were above (1: rounding down or toward zero gives one less) or below
     * (-1: rounding up gives one more) */
    static const struct { uint64_t m; uint16_t se; int adj; } k[7] = {
        { 0x8000000000000000ull, 0x3FFF, 0 },
        { 0xD49A784BCD1B8AFEull, 0x4000, -1 },
        { 0xB8AA3B295C17F0BCull, 0x3FFF, 1 },
        { 0xC90FDAA22168C235ull, 0x4000, 1 },
        { 0x9A209A84FBCFF799ull, 0x3FFD, 1 },
        { 0xB17217F7D1CF79ACull, 0x3FFE, 1 },
        { 0, 0, 0 },
    };
    f80_env e;
    b32_f80 v;
    begin(c, in, &e);
    v.m = k[in->op].m;
    v.se = k[in->op].se;
    if (k[in->op].adj > 0 && (e.rc == F80_RD || e.rc == F80_RZ)) v.m--;
    if (k[in->op].adj < 0 && e.rc == F80_RU) v.m++;
    FPU->sw &= (uint16_t)~SW_C1;
    push(c, v);
}

/* ---- one-operand operations on st0 ------------------------------------------ */

enum { U_CHS, U_ABS, U_TST, U_XAM, U_SQRT, U_RNDINT, U_SIN, U_COS, U_F2XM1, U_TAN };


/* sin, cos via the host; returns 0 when the operand is out of range (C2) */
/* Reduces |x| (below 2^63) modulo pi/2 the way the x87 does, with a 66-bit
 * pi/2, so that large arguments give the hardware's answers. Returns the
 * remainder in [-pi/4, pi/4] and sets *quad to the quotient modulo 4. */
static double reduce_pi2(b32_f80 x, unsigned *quad)
{
    /* pi/2 = (P_HI:P_LO) * 2^-65, a 66-bit integer split 2 + 64 bits */
    static const uint64_t P_HI = 3, P_LO = 0x243F6A8885A308D3ull;
    uint64_t hi = 0, lo = x.m;
    unsigned q = 0;
    int s, exp = F80_EXP(x) ? (int)F80_EXP(x) : 1;
    double d = fabs(f80_to_double(x));
    if (d < 0.78539816339744830962) { *quad = 0; return d; }
    /* |x| = m * 2^(exp - 16383 - 63), so |x| / (pi/2) = m * 2^s / P */
    for (s = exp - 16383 - 63 + 65; s > 0; s--) {
        hi = hi << 1 | lo >> 63;
        lo <<= 1;
        q <<= 1;
        if (hi > P_HI || (hi == P_HI && lo >= P_LO)) {
            hi -= P_HI + (lo < P_LO);
            lo -= P_LO;
            q |= 1;
        }
    }
    /* remainder above pi/4: take the next multiple instead */
    if (hi > 1 || (hi == 1 && lo > (P_LO >> 1 | (P_HI & 1) << 63))) {
        uint64_t nh = P_HI - hi - (P_LO < lo), nl = P_LO - lo;
        *quad = (q + 1) & 3;
        return -ldexp(ldexp((double)nh, 64) + (double)nl, -65);
    }
    *quad = q & 3;
    return ldexp(ldexp((double)hi, 64) + (double)lo, -65);
}

/* sin, cos or tan (op U_SIN, U_COS or U_TAN) of x. Returns 0 when |x| is
 * 2^63 or more (out of range: C2 is set and nothing changes). */
static int trig(f80_env *e, unsigned op, b32_f80 x, b32_f80 *out)
{
    int k = f80_class(x), neg = F80_SIGN(x) != 0;
    unsigned q;
    double r, v;
    if (k == F80_ZERO) { *out = op == U_COS ? F_ONE : x; return 1; }
    if (k == F80_INF) { e->exc |= F80_IE; *out = f80_indefinite; return 1; }
    if (F80_EXP(x) >= 0x3FFF + 63) return 0;
    if (k == F80_DENORMAL) e->exc |= F80_DE;
    e->exc |= F80_PE;
    if (F80_EXP(x) < 0x3FFF - 40) {
        if (op != U_COS && F80_EXP(x) == 0) e->exc |= F80_UE;
        *out = op == U_COS ? F_ONE : x;
        return 1;
    }
    r = reduce_pi2(x, &q);
    if (op == U_SIN) {
        v = (q & 1) ? cos(r) : sin(r);
        if (q & 2) v = -v;
        if (neg) v = -v;
    } else if (op == U_COS) {
        v = (q & 1) ? sin(r) : cos(r);
        if (((q + 1) & 2) != 0) v = -v;
    } else {
        v = (q & 1) ? -1.0 / tan(r) : tan(r);
        if (neg) v = -v;
    }
    *out = f80_from_double(e, v);
    return 1;
}

/* The handlers below call the host's math library, which on some hosts
 * (MinGW) computes with the x87 itself. host_arith may have left the
 * guest's control word loaded; with 24- or 53-bit precision selected the
 * library's results would be good to that many bits only. */
static void host_cw_back(b32_cpu *c)
{
#if B32_HOST_X87
    if (c->host_cw_saved) {
        b32_x87_fldcw(c->host_cw);
        c->host_cw_saved = 0;
    }
#else
    (void)c;
#endif
}

static void x_unary(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 x, r;
    int k;
    begin(c, in, &e);
    host_cw_back(c);
    if (in->op == U_SIN || in->op == U_COS) FPU->sw &= (uint16_t)~SW_C2;
    if (is_empty(c, 0)) {
        if (in->op == U_XAM) { set_cc(c, SW_C3 | SW_C0 | ((st(c, 0).se >> 6) & SW_C1)); return; }
        if (stack_underflow(c)) return;
        if (in->op == U_TST) { set_cc(c, SW_C3 | SW_C2 | SW_C0); return; }
        set_st(c, 0, f80_indefinite);
        return;
    }
    x = st(c, 0);
    k = f80_class(x);
    switch (in->op) {
    case U_CHS: x.se ^= 0x8000; set_st(c, 0, x); FPU->sw &= (uint16_t)~SW_C1; return;
    case U_ABS: x.se &= 0x7FFF; set_st(c, 0, x); FPU->sw &= (uint16_t)~SW_C1; return;
    case U_TST: {
        b32_f80 z = { 0, 0 };
        int rel = f80_compare(&e, x, z, 0);
        finish(c, &e, 1);
        compare_cc(c, rel);
        return;
    }
    case U_XAM: {
        unsigned cc;
        switch (k) {
        case F80_UNSUPPORTED: cc = 0; break;
        case F80_QNAN: case F80_SNAN: cc = SW_C0; break;
        case F80_NORMAL: cc = SW_C2; break;
        case F80_INF: cc = SW_C2 | SW_C0; break;
        case F80_ZERO: cc = SW_C3; break;
        default: cc = SW_C3 | SW_C2; break;
        }
        set_cc(c, cc | (F80_SIGN(x) ? SW_C1 : 0));
        return;
    }
    case U_SQRT: r = f80_sqrt(&e, x); break;
    case U_RNDINT: r = f80_round_int(&e, x); break;
    case U_SIN: case U_COS:
        if (is_nan_class(k)) { f80_nan1(&e, x, &r); break; }
#if B32_HOST_X87
        if (host_trans_ok(c) && host_trans_arg(x) && F80_EXP(x) < 0x3FFF + 63) {
            host_trans(c, &e, in->op == U_SIN ? HT_SIN : HT_COS, x, x, &r, NULL);
            FPU->sw &= (uint16_t)~SW_C2;
            break;
        }
#endif
        if (!trig(&e, in->op, x, &r)) { FPU->sw |= SW_C2; return; }
        FPU->sw &= (uint16_t)~SW_C2;
        break;
    default: /* f2xm1 */
        if (f80_nan1(&e, x, &r)) break;
#if B32_HOST_X87
        if (host_trans_ok(c) && host_trans_arg(x)) { host_trans(c, &e, HT_F2XM1, x, x, &r, NULL); break; }
#endif
        if (k == F80_ZERO) { r = x; break; }
        if (k == F80_INF) { r = F80_SIGN(x) ? f80_make(1, 0x3FFF, 0x8000000000000000ull) : x; break; }
        if (k == F80_DENORMAL) e.exc |= F80_DE;
        e.exc |= F80_PE;
        if (F80_EXP(x) < 0x3FFF - 60) {
            /* 2^x - 1 = x ln 2 for tiny x */
            static const b32_f80 ln2 = { 0xB17217F7D1CF79ACull, 0x3FFE };
            f80_env e2 = e;
            e2.pc = 64;
            r = f80_mul(&e2, x, ln2);
            e.exc |= e2.exc & ~(unsigned)F80_C1;
        } else {
            r = f80_from_double(&e, expm1(f80_to_double(x) * 0.69314718055994530942));
        }
        break;
    }
    if (finish(c, &e, 0)) return;
    set_st(c, 0, r);
}

/* fptan, fsincos (push a second result) and fxtract */
static void x_push2(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 x, r0, r1;
    int k;
    begin(c, in, &e);
    host_cw_back(c);
    if (in->op != 2) FPU->sw &= (uint16_t)~SW_C2;
    if (is_empty(c, 0)) {
        if (stack_underflow(c)) return;
        set_st(c, 0, f80_indefinite);
        push(c, f80_indefinite);
        return;
    }
    if (!is_empty(c, 7)) {
        if (stack_overflow(c)) return;
        set_st(c, 0, f80_indefinite);
        push(c, f80_indefinite);
        return;
    }
    x = st(c, 0);
    k = f80_class(x);
    if (in->op == 2) {                       /* fxtract */
        f80_extract(&e, x, &r0, &r1);
    } else if (is_nan_class(k)) {
        f80_nan1(&e, x, &r0);
        r1 = r0;
    } else if (in->op == 0) {                /* fptan: st0 = tan, push 1 */
        if (k == F80_ZERO) { r0 = x; r1 = F_ONE; }
        else if (k == F80_INF) { e.exc |= F80_IE; r0 = r1 = f80_indefinite; }
        else if (F80_EXP(x) >= 0x3FFF + 63) { FPU->sw |= SW_C2; return; }
#if B32_HOST_X87
        else if (host_trans_ok(c)) host_trans(c, &e, HT_PTAN, x, x, &r0, &r1);
#endif
        else {
            if (k == F80_DENORMAL) e.exc |= F80_DE;
            e.exc |= F80_PE;
            trig(&e, U_TAN, x, &r0);
            r1 = F_ONE;
        }
        FPU->sw &= (uint16_t)~SW_C2;
    } else {                                 /* fsincos: st0 = sin, push cos */
#if B32_HOST_X87
        if (host_trans_ok(c) && host_trans_arg(x) && F80_EXP(x) < 0x3FFF + 63) {
            host_trans(c, &e, HT_SINCOS, x, x, &r0, &r1);
            FPU->sw &= (uint16_t)~SW_C2;
            if (finish(c, &e, 0)) return;
            set_st(c, 0, r0);
            push(c, r1);
            return;
        }
#endif
        if (!trig(&e, U_SIN, x, &r0)) { FPU->sw |= SW_C2; return; }
        trig(&e, U_COS, x, &r1);
        FPU->sw &= (uint16_t)~SW_C2;
    }
    if (finish(c, &e, 0)) return;
    set_st(c, 0, r0);
    push(c, r1);
}

/* fyl2x, fyl2xp1, fpatan (st1 = f(st1, st0), pop), fscale, fprem, fprem1 */
enum { B_YL2X, B_YL2XP1, B_PATAN, B_SCALE, B_PREM, B_PREM1 };

/* The value of a finite x scaled by 2^-shift, as a double (inf or 0 when
 * out of range), and the exponent of x's top set bit. */
static double scaled(b32_f80 x, int shift)
{
    int ex = F80_EXP(x) ? (int)F80_EXP(x) : 1;
    double d;
    if (f80_class(x) == F80_INF) d = INFINITY;
    else d = ldexp((double)x.m, ex - 16383 - 63 - shift);
    return F80_SIGN(x) ? -d : d;
}

static int top_exp(b32_f80 x)
{
    int ex = F80_EXP(x) ? (int)F80_EXP(x) : 1, n = 0;
    uint64_t m = x.m;
    if (!m) return -20000;
    while (!(m >> 63)) { m <<= 1; n++; }
    return ex - 16383 - n;
}

static const b32_f80 F_LOG2E = { 0xB8AA3B295C17F0BCull, 0x3FFF };

/* y * l at full precision, with l inexact */
static b32_f80 mul_inexact(f80_env *e, b32_f80 y, b32_f80 l)
{
    f80_env e2 = *e;
    b32_f80 r;
    e2.pc = 64;
    e2.exc = 0;
    r = f80_mul(&e2, y, l);
    e->exc |= e2.exc | F80_PE;
    if (F80_EXP(r) == 0 && r.m) e->exc |= F80_UE;
    return r;
}

static b32_f80 log2_of(f80_env *e, b32_f80 x, int plus1, b32_f80 y)
{
    /* y * log2(x) or y * log2(x + 1) */
    b32_f80 r, l;
    int kx = f80_class(x), ky = f80_class(y), ex;
    if (f80_nan2(e, y, x, &r)) return r;
    if (kx == F80_DENORMAL || ky == F80_DENORMAL) e->exc |= F80_DE;
    if (!plus1) {
        if (F80_SIGN(x) && kx != F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
        if (kx == F80_ZERO) {
            if (ky == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
            e->exc |= F80_ZE;
            return f80_make(!F80_SIGN(y), 0x7FFF, 0x8000000000000000ull);
        }
        if (kx == F80_INF) {
            if (ky == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
            return f80_make(F80_SIGN(y), 0x7FFF, 0x8000000000000000ull);
        }
        if (x.se == 0x3FFF && x.m == 0x8000000000000000ull) {     /* log2(1) = 0 */
            if (ky == F80_INF) { e->exc |= F80_IE; return f80_indefinite; }
            return f80_make(F80_SIGN(y), 0, 0);
        }
        if (ky == F80_ZERO) return f80_make(F80_SIGN(y) ^ (top_exp(x) < 0), 0, 0);
        ex = top_exp(x);
        if (ex == -1 || ex == 0) {
            /* near 1: log2(x) = log1p(x - 1) / ln 2, with x - 1 exact */
            f80_env e2 = *e;
            e2.pc = 64;
            l = f80_sub(&e2, x, F_ONE);
            l = f80_from_double(e, log1p(f80_to_double(l)) * 1.44269504088896340736);
        } else {
            l = f80_from_double(e, (double)ex + log2(scaled(x, ex)));
        }
    } else {
        if (kx == F80_ZERO) {
            if (ky == F80_INF) { e->exc |= F80_IE; return f80_indefinite; }
            return f80_make(F80_SIGN(x) ^ F80_SIGN(y), 0, 0);
        }
        if (kx == F80_INF) {
            if (F80_SIGN(x) || ky == F80_ZERO) { e->exc |= F80_IE; return f80_indefinite; }
            return f80_make(F80_SIGN(y), 0x7FFF, 0x8000000000000000ull);
        }
        if (ky == F80_ZERO) return f80_make(F80_SIGN(y) ^ F80_SIGN(x), 0, 0);
        if (ky == F80_INF) return f80_make(F80_SIGN(y) ^ F80_SIGN(x), 0x7FFF, 0x8000000000000000ull);
        /* outside the domain (x <= -1) real CPUs return x unchanged for a
         * finite nonzero y; a zero or infinite y decides first */
        if (F80_SIGN(x) && top_exp(x) >= 0) { e->exc |= F80_PE; return x; }
        ex = top_exp(x);
        if (ex < -60) {
            /* log2(1 + x) = x log2(e) for tiny x: multiply in the order that
             * keeps the intermediate product out of the denormal range */
            if (ex < -16000 && top_exp(y) > 0) return mul_inexact(e, mul_inexact(e, x, y), F_LOG2E);
            return mul_inexact(e, mul_inexact(e, x, F_LOG2E), y);
        }
        if (ex > 60) l = f80_from_double(e, (double)ex + log2(scaled(x, ex)));
        else l = f80_from_double(e, log1p(scaled(x, 0)) * 1.44269504088896340736);
    }
    if (ky == F80_INF) return f80_make(F80_SIGN(y) ^ F80_SIGN(l), 0x7FFF, 0x8000000000000000ull);
    return mul_inexact(e, y, l);
}

/* atan(y / x) in the quadrant of (x, y) */
static b32_f80 patan(f80_env *e, b32_f80 y, b32_f80 x)
{
    b32_f80 r;
    int kx = f80_class(x), ky = f80_class(y), sh;
    if (f80_nan2(e, y, x, &r)) return r;
    if (kx == F80_DENORMAL || ky == F80_DENORMAL) e->exc |= F80_DE;
    if (!F80_SIGN(x) && (ky == F80_ZERO || (kx == F80_INF && ky != F80_INF)))
        return f80_make(F80_SIGN(y), 0, 0);                   /* exact zero */
    e->exc |= F80_PE;
    if (!F80_SIGN(x) && kx != F80_ZERO && kx != F80_INF && ky != F80_INF &&
        top_exp(y) - top_exp(x) < -40) {
        /* atan(t) = t to full precision for tiny t */
        f80_env e2 = *e;
        e2.pc = 64;
        e2.exc = 0;
        r = f80_div(&e2, y, x);
        e->exc |= e2.exc & ~(unsigned)F80_C1;
        if (F80_EXP(r) == 0 && r.m) e->exc |= F80_UE;
        return r;
    }
    /* atan2 does not change when both are scaled alike: bring the finite
     * nonzero one with the larger exponent near 1 */
    sh = 0;
    if (kx != F80_ZERO && kx != F80_INF) sh = top_exp(x);
    if (ky != F80_ZERO && ky != F80_INF && (sh == 0 || top_exp(y) > sh)) sh = top_exp(y);
    return f80_from_double(e, atan2(scaled(y, sh), scaled(x, sh)));
}

static void x_binary(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    b32_f80 x, y, r;
    begin(c, in, &e);
    host_cw_back(c);
    if (in->op >= B_PREM) FPU->sw &= (uint16_t)~SW_C2;
    if (is_empty(c, 0) || is_empty(c, 1)) {
        if (stack_underflow(c)) return;
        if (in->op <= B_PATAN) { set_st(c, 1, f80_indefinite); pop(c); }
        else set_st(c, 0, f80_indefinite);
        return;
    }
    x = st(c, 0);
    y = st(c, 1);
#if B32_HOST_X87
    if (in->op <= B_PATAN && host_trans_ok(c) && host_trans_arg(x) && host_trans_arg(y)) {
        host_trans(c, &e, in->op == B_YL2X ? HT_YL2X : in->op == B_YL2XP1 ? HT_YL2XP1 : HT_PATAN, x, y, &r, NULL);
        if (finish(c, &e, 0)) return;
        set_st(c, 1, r);
        pop(c);
        return;
    }
#endif
    switch (in->op) {
    case B_YL2X: r = log2_of(&e, x, 0, y); break;
    case B_YL2XP1: r = log2_of(&e, x, 1, y); break;
    case B_PATAN: r = patan(&e, y, x); break;
    case B_SCALE:
        r = f80_scale(&e, x, y);
        if (finish(c, &e, 0)) return;
        set_st(c, 0, r);
        return;
    default: {
        unsigned q;
        int partial;
        r = f80_rem(&e, x, y, in->op == B_PREM1, &q, &partial);
        if (finish(c, &e, 1)) return;
        set_st(c, 0, r);
        /* a NaN result leaves C0 and C3 alone; a partial one clears them */
        if (is_nan_class(f80_class(r))) FPU->sw &= (uint16_t)~(SW_C1 | SW_C2);
        else if (partial) set_cc(c, SW_C2);
        else set_cc(c, ((q & 4) ? SW_C0 : 0) | ((q & 2) ? SW_C3 : 0) | ((q & 1) ? SW_C1 : 0));
        return;
    }
    }
    if (finish(c, &e, 0)) return;
    set_st(c, 1, r);
    pop(c);
}

/* ---- control ----------------------------------------------------------------- */

static uint16_t full_sw(const b32_cpu *c)
{
    return (uint16_t)((FPU->sw & ~0x3800u) | ((unsigned)FPU->top << 11));
}

static unsigned tag_of(const b32_cpu *c, unsigned p)
{
    if ((FPU->empty >> p) & 1) return 3;
    switch (f80_class(FPU->st[p])) {
    case F80_NORMAL: return 0;
    case F80_ZERO: return 1;
    default: return 2;
    }
}

static uint16_t full_tw(const b32_cpu *c)
{
    unsigned p, tw = 0;
    for (p = 0; p < 8; p++) tw |= tag_of(c, p) << (2 * p);
    return (uint16_t)tw;
}

static void set_sw(b32_cpu *c, uint16_t sw)
{
    FPU->top = (uint8_t)((sw >> 11) & 7);
    FPU->sw = (uint16_t)(sw & ~0x3800u);
}

static void set_tw(b32_cpu *c, uint16_t tw)
{
    unsigned p;
    FPU->empty = 0;
    for (p = 0; p < 8; p++) if (((tw >> (2 * p)) & 3) == 3) FPU->empty |= (uint8_t)(1u << p);
}

static void x_fninit(b32_cpu *c, const b32_insn *in) { (void)in; fpu_init(c); }
static void x_fnclex(b32_cpu *c, const b32_insn *in) { (void)in; FPU->sw &= (uint16_t)~(SW_EXC | SW_SF | SW_ES | SW_B); }
static void x_fldcw(b32_cpu *c, const b32_insn *in)
{
    uint16_t cw = (uint16_t)b32_rd16(c, b32_ea(c, in));
    FPU->cw = CW_LOAD(cw);
    /* unmasking a pending exception makes it an error at the next insn */
    if (FPU->sw & ~FPU->cw & SW_EXC) FPU->sw |= SW_ES | SW_B;
    else FPU->sw &= (uint16_t)~(SW_ES | SW_B);
}
static void x_fnstcw(b32_cpu *c, const b32_insn *in) { b32_wr16(c, b32_ea(c, in), FPU->cw); }
static void x_fnstsw(b32_cpu *c, const b32_insn *in) { b32_wr16(c, b32_ea(c, in), full_sw(c)); }
static void x_fnstsw_ax(b32_cpu *c, const b32_insn *in) { (void)in; b32_sreg16(c, B32_EAX, full_sw(c)); }

static void x_ffree(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    begin(c, in, &e);
    set_cc(c, 0);
    FPU->empty |= (uint8_t)(1u << phys(c, in->rm));
    if (in->op) pop(c);        /* ffreep */
}

static void x_incdec(b32_cpu *c, const b32_insn *in)
{
    f80_env e;
    begin(c, in, &e);
    FPU->top = (uint8_t)((FPU->top + (in->op ? 1u : 7u)) & 7);
    FPU->sw &= (uint16_t)~SW_C1;
}

static void x_fnop(b32_cpu *c, const b32_insn *in) { f80_env e; begin(c, in, &e); }

static void fwait_fn(b32_cpu *c, const b32_insn *in)
{
    (void)in;
    if (FPU->sw & SW_ES) b32_raise(c, B32_EXIT_FPU);
}
const b32_handler b32_h_fwait = fwait_fn;

/* fnstenv / fldenv / fnsave / frstor. in->osz selects the 16- or 32-bit
 * layout; in->op: 0 stenv 1 ldenv 2 save 3 rstor */
static uint32_t env_size(const b32_insn *in) { return in->osz == 2 ? 14 : 28; }

static void store_env(b32_cpu *c, const b32_insn *in, uint32_t a)
{
    if (in->osz == 2) {
        b32_wr16(c, a + 0, FPU->cw);
        b32_wr16(c, a + 2, full_sw(c));
        b32_wr16(c, a + 4, full_tw(c));
        b32_wr16(c, a + 6, FPU->fip);
        b32_wr16(c, a + 8, c->seg_sel[B32_CS]);
        b32_wr16(c, a + 10, FPU->fdp);
        b32_wr16(c, a + 12, c->seg_sel[B32_DS]);
    } else {
        b32_wr32(c, a + 0, 0xFFFF0000u | FPU->cw);
        b32_wr32(c, a + 4, 0xFFFF0000u | full_sw(c));
        b32_wr32(c, a + 8, 0xFFFF0000u | full_tw(c));
        b32_wr32(c, a + 12, FPU->fip);
        b32_wr32(c, a + 16, c->seg_sel[B32_CS] | ((uint32_t)(FPU->fop & 0x7FF) << 16));
        b32_wr32(c, a + 20, FPU->fdp);
        b32_wr32(c, a + 24, 0xFFFF0000u | c->seg_sel[B32_DS]);
    }
}

static void load_env(b32_cpu *c, const b32_insn *in, uint32_t a)
{
    if (in->osz == 2) {
        FPU->cw = CW_LOAD(b32_rd16(c, a));
        set_sw(c, (uint16_t)b32_rd16(c, a + 2));
        set_tw(c, (uint16_t)b32_rd16(c, a + 4));
        FPU->fip = b32_rd16(c, a + 6);
        FPU->fdp = b32_rd16(c, a + 10);
        FPU->fop = 0;
    } else {
        FPU->cw = CW_LOAD(b32_rd16(c, a));
        set_sw(c, (uint16_t)b32_rd16(c, a + 4));
        set_tw(c, (uint16_t)b32_rd16(c, a + 8));
        FPU->fip = b32_rd32(c, a + 12);
        FPU->fop = (uint16_t)((b32_rd32(c, a + 16) >> 16) & 0x7FF);
        FPU->fdp = b32_rd32(c, a + 20);
    }
    if (FPU->sw & ~FPU->cw & SW_EXC) FPU->sw |= SW_ES | SW_B;
    else FPU->sw &= (uint16_t)~(SW_ES | SW_B);
}

static void x_env(b32_cpu *c, const b32_insn *in)
{
    uint32_t a = b32_ea(c, in), n = env_size(in), i;
    switch (in->op) {
    case 0:
        b32_probe_write(c, a, n);
        store_env(c, in, a);
        FPU->cw |= SW_EXC;
        break;
    case 1:
        b32_probe_read(c, a, n);
        load_env(c, in, a);
        break;
    case 2:
        b32_probe_write(c, a, n + 80);
        store_env(c, in, a);
        for (i = 0; i < 8; i++) {
            b32_f80 v = FPU->st[phys(c, i)];
            b32_wr64(c, a + n + 10 * i, v.m);
            b32_wr16(c, a + n + 10 * i + 8, v.se);
        }
        fpu_init(c);
        break;
    default: {
        b32_f80 regs[8];
        b32_probe_read(c, a, n + 80);
        for (i = 0; i < 8; i++) {
            regs[i].m = b32_rd64(c, a + n + 10 * i);
            regs[i].se = (uint16_t)b32_rd16(c, a + n + 10 * i + 8);
        }
        load_env(c, in, a);
        for (i = 0; i < 8; i++) FPU->st[phys(c, i)] = regs[i];
        break;
    }
    }
}

/* fxsave / fxrstor (0F AE /0, /1) and ldmxcsr / stmxcsr (/2, /3) */
#define MXCSR_MASK 0xFFFFu

static void put16(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void put32(uint8_t *p, uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
static void put64(uint8_t *p, uint64_t v) { put32(p, (uint32_t)v); put32(p + 4, (uint32_t)(v >> 32)); }
static uint32_t get16(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8; }
static uint32_t get32(const uint8_t *p) { return get16(p) | get16(p + 2) << 16; }
static uint64_t get64(const uint8_t *p) { return get32(p) | (uint64_t)get32(p + 4) << 32; }

void b32_cpu_get_fxstate(const b32_cpu *c, uint8_t out[512])
{
    unsigned i, abridged = 0;
    b32_jit_unpark((b32_cpu *)(uintptr_t)c);
    memset(out, 0, 512);
    for (i = 0; i < 8; i++) if (!((FPU->empty >> i) & 1)) abridged |= 1u << i;
    put16(out + 0, FPU->cw);
    put16(out + 2, full_sw(c));
    out[4] = (uint8_t)abridged;
    put16(out + 6, FPU->fop);
    put32(out + 8, FPU->fip);
    put32(out + 12, c->seg_sel[B32_CS]);
    put32(out + 16, FPU->fdp);
    put32(out + 20, c->seg_sel[B32_DS]);
    put32(out + 24, c->mxcsr);
    put32(out + 28, MXCSR_MASK);
    for (i = 0; i < 8; i++) {
        b32_f80 v = FPU->st[phys(c, i)];
        put64(out + 32 + 16 * i, v.m);
        put16(out + 40 + 16 * i, v.se);
    }
    for (i = 0; i < 8; i++) memcpy(out + 160 + 16 * i, c->xmm[i].b, 16);
}

b32_status b32_cpu_set_fxstate(b32_cpu *c, const uint8_t in[512])
{
    unsigned i;
    uint32_t mx = get32(in + 24);
    b32_jit_unpark(c);
    if (mx & ~MXCSR_MASK) return B32_ERR_INVAL;
    FPU->cw = CW_LOAD(get16(in));
    set_sw(c, (uint16_t)get16(in + 2));
    FPU->empty = (uint8_t)~in[4];
    FPU->fop = (uint16_t)(get16(in + 6) & 0x7FF);
    FPU->fip = get32(in + 8);
    FPU->fdp = get32(in + 16);
    c->mxcsr = mx;
    for (i = 0; i < 8; i++) {
        b32_f80 v;
        v.m = get64(in + 32 + 16 * i);
        v.se = (uint16_t)get16(in + 40 + 16 * i);
        FPU->st[phys(c, i)] = v;
    }
    for (i = 0; i < 8; i++) memcpy(c->xmm[i].b, in + 160 + 16 * i, 16);
    if (FPU->sw & ~FPU->cw & SW_EXC) FPU->sw |= SW_ES | SW_B;
    else FPU->sw &= (uint16_t)~(SW_ES | SW_B);
    return B32_OK;
}

static void fxsave_fn(b32_cpu *c, const b32_insn *in)
{
    uint32_t a = b32_ea(c, in), i;
    uint8_t buf[512];
    if (a & 15) b32_raise(c, B32_EXIT_GP);
    b32_probe_write(c, a, 512);
    b32_cpu_get_fxstate(c, buf);
    for (i = 0; i < 512; i += 4) b32_wr32(c, a + i, get32(buf + i));
}

static void fxrstor_fn(b32_cpu *c, const b32_insn *in)
{
    uint32_t a = b32_ea(c, in), i;
    uint8_t buf[512];
    if (a & 15) b32_raise(c, B32_EXIT_GP);
    b32_probe_read(c, a, 512);
    for (i = 0; i < 512; i += 4) put32(buf + i, b32_rd32(c, a + i));
    if (b32_cpu_set_fxstate(c, buf) != B32_OK) b32_raise(c, B32_EXIT_GP);
}

static void ldmxcsr_fn(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = b32_rd32(c, b32_ea(c, in));
    if (v & ~MXCSR_MASK) b32_raise(c, B32_EXIT_GP);
    c->mxcsr = v;
}
static void stmxcsr_fn(b32_cpu *c, const b32_insn *in) { b32_wr32(c, b32_ea(c, in), c->mxcsr); }

const b32_handler b32_h_fxsave = fxsave_fn, b32_h_fxrstor = fxrstor_fn,
                  b32_h_ldmxcsr = ldmxcsr_fn, b32_h_stmxcsr = stmxcsr_fn;

/* ---- decoding ------------------------------------------------------------------- */

#define SEL(f, o, i) do { in->fn = (f); in->op = (uint8_t)(o); in->imm = (i); } while (0)

void b32_x87_select(b32_insn *in, unsigned opcode, unsigned m)
{
    unsigned x = opcode & 7, r = (m >> 3) & 7, i = m & 7;
    in->imm2 = (x << 8) | m;
    in->fn = b32_h_ud;
    if (in->mem) {
        switch (x) {
        case 0: SEL(x_arith_mem, r, MF32); return;
        case 2: SEL(x_arith_mem, r, MI32); return;
        case 4: SEL(x_arith_mem, r, MF64); return;
        case 6: SEL(x_arith_mem, r, MI16); return;
        case 1:
            switch (r) {
            case 0: SEL(x_fld_mem, 0, 0); return;
            case 2: SEL(x_fst_mem, 0, 0); return;
            case 3: SEL(x_fst_mem, 1, 0); return;
            case 4: SEL(x_env, 1, 0); return;
            case 5: SEL(x_fldcw, 0, 0); return;
            case 6: SEL(x_env, 0, 0); return;
            case 7: SEL(x_fnstcw, 0, 0); return;
            default: return;
            }
        case 3:
            switch (r) {
            case 0: SEL(x_fld_mem, 0, 4); return;
            case 1: SEL(x_fist, 3, 32); return;
            case 2: SEL(x_fist, 0, 32); return;
            case 3: SEL(x_fist, 1, 32); return;
            case 5: SEL(x_fld_mem, 0, 2); return;
            case 7: SEL(x_fst_mem, 1, 2); return;
            default: return;
            }
        case 5:
            switch (r) {
            case 0: SEL(x_fld_mem, 0, 1); return;
            case 1: SEL(x_fist, 3, 64); return;
            case 2: SEL(x_fst_mem, 0, 1); return;
            case 3: SEL(x_fst_mem, 1, 1); return;
            case 4: SEL(x_env, 3, 0); return;
            case 6: SEL(x_env, 2, 0); return;
            case 7: SEL(x_fnstsw, 0, 0); return;
            default: return;
            }
        default: /* 7 */
            switch (r) {
            case 0: SEL(x_fld_mem, 0, 3); return;
            case 1: SEL(x_fist, 3, 16); return;
            case 2: SEL(x_fist, 0, 16); return;
            case 3: SEL(x_fist, 1, 16); return;
            case 4: SEL(x_fld_mem, 0, 6); return;
            case 5: SEL(x_fld_mem, 0, 5); return;
            case 6: SEL(x_fbstp, 0, 0); return;
            default: SEL(x_fist, 1, 64); return;
            }
        }
    }
    in->rm = (uint8_t)i;
    switch (x) {
    case 0: SEL(x_arith_reg, r, 0); return;
    case 4:
        /* dest st(i); sub/subr and div/divr swap meanings here */
        if (r == 2 || r == 3) { SEL(x_arith_reg, r, 0); return; }
        SEL(x_arith_reg, r >= 4 ? (r ^ 1) : r, 1);
        return;
    case 6:
        if (r == 2) { SEL(x_arith_reg, 3, 2); return; }            /* fcomp alias */
        if (r == 3) { if (i == 1) SEL(x_fcom_misc, 0, 2); return; } /* fcompp */
        SEL(x_arith_reg, r >= 4 ? (r ^ 1) : r, 3);
        return;
    case 1:
        switch (r) {
        case 0: SEL(x_fld_st, 0, 0); return;
        case 1: SEL(x_fxch, 0, 0); return;
        case 2: if (i == 0) SEL(x_fnop, 0, 0); return;
        case 3: SEL(x_fst_st, 1, 0); return;                        /* fstp1 alias */
        case 4:
            switch (i) {
            case 0: SEL(x_unary, U_CHS, 0); return;
            case 1: SEL(x_unary, U_ABS, 0); return;
            case 4: SEL(x_unary, U_TST, 0); return;
            case 5: SEL(x_unary, U_XAM, 0); return;
            default: return;
            }
        case 5: if (i < 7) SEL(x_fldconst, i, 0); return;
        case 6:
            switch (i) {
            case 0: SEL(x_unary, U_F2XM1, 0); return;
            case 1: SEL(x_binary, B_YL2X, 0); return;
            case 2: SEL(x_push2, 0, 0); return;
            case 3: SEL(x_binary, B_PATAN, 0); return;
            case 4: SEL(x_push2, 2, 0); return;
            case 5: SEL(x_binary, B_PREM1, 0); return;
            case 6: SEL(x_incdec, 0, 0); return;
            default: SEL(x_incdec, 1, 0); return;
            }
        default:
            switch (i) {
            case 0: SEL(x_binary, B_PREM, 0); return;
            case 1: SEL(x_binary, B_YL2XP1, 0); return;
            case 2: SEL(x_unary, U_SQRT, 0); return;
            case 3: SEL(x_push2, 1, 0); return;
            case 4: SEL(x_unary, U_RNDINT, 0); return;
            case 5: SEL(x_binary, B_SCALE, 0); return;
            case 6: SEL(x_unary, U_SIN, 0); return;
            default: SEL(x_unary, U_COS, 0); return;
            }
        }
    case 2: {
        static const uint8_t cc[4] = { 2, 4, 6, 0xA };            /* b e be u */
        if (r < 4) { SEL(x_fcmov, cc[r], 0); return; }
        if (r == 5 && i == 1) { SEL(x_fcom_misc, 1, 2); return; }   /* fucompp */
        return;
    }
    case 3: {
        static const uint8_t cc[4] = { 3, 5, 7, 0xB };            /* nb ne nbe nu */
        if (r < 4) { SEL(x_fcmov, cc[r], 0); return; }
        if (r == 4) {
            if (i == 2) SEL(x_fnclex, 0, 0);
            else if (i == 3) SEL(x_fninit, 0, 0);
            else if (i == 0 || i == 1 || i == 4) SEL(x_fnop, 0, 0);  /* feni fdisi fsetpm */
            return;
        }
        if (r == 5) { SEL(x_fcomi, 1, 0); return; }
        if (r == 6) { SEL(x_fcomi, 0, 0); return; }
        return;
    }
    case 5:
        switch (r) {
        case 0: SEL(x_ffree, 0, 0); return;
        case 1: SEL(x_fxch, 0, 0); return;
        case 2: SEL(x_fst_st, 0, 0); return;
        case 3: SEL(x_fst_st, 1, 0); return;
        case 4: SEL(x_fcom_misc, 1, 0); return;
        case 5: SEL(x_fcom_misc, 1, 1); return;
        default: return;
        }
    default: /* 7 */
        switch (r) {
        case 0: SEL(x_ffree, 1, 0); return;
        case 1: SEL(x_fxch, 0, 0); return;
        case 2: case 3: SEL(x_fst_st, 1, 0); return;
        case 4: if (i == 0) SEL(x_fnstsw_ax, 0, 0); return;
        case 5: SEL(x_fcomi, 1, 1); return;
        case 6: SEL(x_fcomi, 0, 1); return;
        default: return;
        }
    }
}

/* ---- the JIT's view (jit.c) ---------------------------------------------------- */

/* How translated code may run an x87 record on the host's own x87 unit,
 * which it does only while the guest masks every exception: the hardware
 * then produces the same results, status word and stack faults as the
 * handlers here. 0: leave it to the handler. Otherwise B32_X87J_* bits,
 * with the memory operand's size in bits 8..15. BCD, fisttp (SSE3), finit
 * and the environment instructions stay with the handlers. */
unsigned b32_x87_jit_class(const b32_insn *in)
{
    static const uint8_t amem[4] = { 4, 4, 8, 2 };          /* by MF32 MI32 MF64 MI16 */
    static const uint8_t ld[6] = { 4, 8, 10, 2, 4, 8 };
    b32_handler f = in->fn;
    if (f == b32_h_fwait) return B32_X87J_CTRL;
    if (f == x_arith_mem) return B32_X87J_RD | (unsigned)amem[in->imm & 3] << 8;
    if (f == x_fld_mem) return in->imm < 6 ? B32_X87J_RD | (unsigned)ld[in->imm] << 8 : 0;
    if (f == x_fst_mem) return B32_X87J_WR | (unsigned)ld[in->imm] << 8;
    if (f == x_fist) return (in->op & 2) ? 0 : B32_X87J_WR | (in->imm / 8) << 8;
    if (f == x_arith_reg || f == x_fcom_misc || f == x_fld_st || f == x_fst_st || f == x_fxch ||
        f == x_fldconst || f == x_ffree || f == x_incdec || f == x_fnop)
        return B32_X87J_OK;
    /* transcendentals too: where CPUs disagree in the last bits, the
     * host's answer is the one to give (the handlers agree to ~50 bits) */
    if (f == x_unary || f == x_binary || f == x_push2) return B32_X87J_OK;
    if (f == x_fcmov) return B32_X87J_FCMOV;
    if (f == x_fcomi) return B32_X87J_FCOMI;
    if (f == x_fnclex) return B32_X87J_CTRL;
    if (f == x_fldcw) return B32_X87J_CTRL | B32_X87J_FLDCW | B32_X87J_RD | 2u << 8;
    if (f == x_fnstcw || f == x_fnstsw) return B32_X87J_CTRL | B32_X87J_WR | 2u << 8;
    if (f == x_fnstsw_ax) return B32_X87J_CTRL | B32_X87J_SWAX;
    if (f == x_env && in->osz != 2 && in->op == 0) return B32_X87J_CTRL | B32_X87J_STENV | B32_X87J_WR | 28u << 8;
    if (f == x_env && in->osz != 2 && in->op == 1) return B32_X87J_CTRL | B32_X87J_LDENV | B32_X87J_RD | 28u << 8;
    return 0;
}

/* The 108-byte fnsave/frstor image (32-bit protected-mode layout: control,
 * status and tag words, instruction and operand pointers, then st(0) to
 * st(7) in stack order). Returns 0, building nothing, when the host must
 * not run this state: an exception unmasked or one pending. */
int b32_x87_to_image(b32_cpu *c, uint8_t img[108])
{
    unsigned i;
    if ((FPU->cw & SW_EXC) != SW_EXC || (FPU->sw & SW_ES)) return 0;
    memset(img, 0, 28);
    put32(img, 0xFFFF0000u | FPU->cw);
    put32(img + 4, 0xFFFF0000u | full_sw(c));
    put32(img + 8, 0xFFFF0000u | full_tw(c));
    for (i = 0; i < 8; i++) {
        b32_f80 v = st(c, i);
        put64(img + 28 + 10 * i, v.m);
        put16(img + 36 + 10 * i, v.se);
    }
    return 1;
}

/* Reads back what fnsave stored. fip, fop and fdp are not taken: the host's
 * are host addresses, and translated code keeps the guest's up to date. */
void b32_x87_from_image(b32_cpu *c, const uint8_t img[108])
{
    unsigned i;
    FPU->cw = (uint16_t)get16(img);
    set_sw(c, (uint16_t)get16(img + 4));
    set_tw(c, (uint16_t)get16(img + 8));
    for (i = 0; i < 8; i++) {
        b32_f80 v;
        v.m = get64(img + 28 + 10 * i);
        v.se = (uint16_t)get16(img + 36 + 10 * i);
        FPU->st[phys(c, i)] = v;
    }
}

/* ---- host access to the register stack (HLE returns, the call bridge) ---- */

int b32_fpu_push80(b32_cpu *c, b32_f80 v) { return push(c, v); }

b32_f80 b32_fpu_pop80(b32_cpu *c)
{
    b32_f80 v;
    if (is_empty(c, 0)) {
        stack_underflow(c);
        return f80_indefinite;
    }
    v = st(c, 0);
    pop(c);
    return v;
}

b32_f80 b32_fpu_st80(const b32_cpu *c, unsigned i)
{
    return is_empty(c, i & 7) ? f80_indefinite : st(c, i & 7);
}

void b32_cpu_fpu_push(b32_cpu *c, double d)
{
    f80_env e;
    e.rc = F80_RN; e.pc = 64; e.exc = 0; e.fmt = 0;
    b32_jit_unpark(c);
    push(c, f80_from_double(&e, d));
}

double b32_cpu_fpu_pop(b32_cpu *c) { b32_jit_unpark(c); return f80_to_double(b32_fpu_pop80(c)); }
