/*
 * Integer instruction handlers.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the Intel SDM and AMD APM descriptions. Each handler runs one
 * decoded instruction. Rules every handler follows:
 *   - Size index sz: 0 = 8-bit, 1 = 16-bit, 2 = 32-bit.
 *   - Memory is read and written before registers and flags are committed,
 *     so a fault leaves the architectural state as it was and the
 *     instruction can be restarted.
 *   - Non-branch handlers never touch eip; the block ends with an
 *     instruction that sets it.
 */
#include "ops.h"

/* ---- size helpers ------------------------------------------------------- */

#define SZ_MASK(sz) ((sz) == 0 ? 0xFFu : (sz) == 1 ? 0xFFFFu : 0xFFFFFFFFu)
#define SZ_SIGN(sz) ((sz) == 0 ? 0x80u : (sz) == 1 ? 0x8000u : 0x80000000u)
#define SZ_BITS(sz) ((sz) == 0 ? 8u : (sz) == 1 ? 16u : 32u)
#define SZ_BYTES(sz) ((sz) == 0 ? 1u : (sz) == 1 ? 2u : 4u)


B32_INLINE uint32_t rreg(const b32_cpu *c, unsigned i, unsigned sz)
{
    if (sz == 0) return b32_greg8(c, i);
    if (sz == 1) return c->r[i] & 0xFFFFu;
    return c->r[i];
}
B32_INLINE void wreg(b32_cpu *c, unsigned i, uint32_t v, unsigned sz)
{
    if (sz == 0) b32_sreg8(c, i, v);
    else if (sz == 1) b32_sreg16(c, i, v);
    else c->r[i] = v;
}
B32_INLINE uint32_t rmem(b32_cpu *c, uint32_t a, unsigned sz)
{
    if (sz == 0) return b32_rd8(c, a);
    if (sz == 1) return b32_rd16(c, a);
    return b32_rd32(c, a);
}
B32_INLINE void wmem(b32_cpu *c, uint32_t a, uint32_t v, unsigned sz)
{
    if (sz == 0) b32_wr8(c, a, v);
    else if (sz == 1) b32_wr16(c, a, v);
    else b32_wr32(c, a, v);
}
B32_INLINE uint32_t sext(uint32_t v, unsigned sz)
{
    if (sz == 0) return (uint32_t)(int32_t)(int8_t)v;
    if (sz == 1) return (uint32_t)(int32_t)(int16_t)v;
    return v;
}

/* Status flags for a result: SF, ZF, PF (AF/CF/OF left to the caller). */
B32_INLINE uint32_t szp(uint32_t r, unsigned sz)
{
    uint32_t f = b32_parity_table[r & 0xFF];
    r &= SZ_MASK(sz);
    if (r == 0) f |= B32_FLAG_ZF;
    if (r & SZ_SIGN(sz)) f |= B32_FLAG_SF;
    return f;
}

/* Pending flag update: computed first, committed after memory writes. */
typedef struct { uint32_t op, res, a, b, cf; } ccrec;

B32_INLINE void cc_commit(b32_cpu *c, const ccrec *k)
{
    c->cc_op = k->op; c->cc_res = k->res; c->cc_a = k->a; c->cc_b = k->b; c->cc_cf = k->cf;
}

/* op: 0 add, 1 or, 2 adc, 3 sbb, 4 and, 5 sub, 6 xor, 7 cmp */
B32_INLINE uint32_t alu_calc(const b32_cpu *c, unsigned op, unsigned sz,
                             uint32_t a, uint32_t b, ccrec *k)
{
    uint32_t r;
    k->a = a; k->b = b; k->cf = 0;
    switch (op) {
    case 0: r = a + b; k->op = B32_CC_ADD | sz; break;
    case 1: r = a | b; k->op = B32_CC_LOGIC | sz; break;
    case 2: k->cf = b32_get_cf(c); r = a + b + k->cf; k->op = B32_CC_ADC | sz; break;
    case 3: k->cf = b32_get_cf(c); r = a - b - k->cf; k->op = B32_CC_SBB | sz; break;
    case 4: r = a & b; k->op = B32_CC_LOGIC | sz; break;
    case 6: r = a ^ b; k->op = B32_CC_LOGIC | sz; break;
    default: r = a - b; k->op = B32_CC_SUB | sz; break;
    }
    r &= SZ_MASK(sz);
    k->res = r;
    return r;
}

/* ---- ALU group ---------------------------------------------------------- */

#define DEF_ALU(OP, SZ, MEM)                                                    \
static void alu_rm_r_##OP##_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)        \
{                                                                               \
    ccrec k; uint32_t a, r, b = rreg(c, in->reg, SZ);                          \
    if (MEM) {                                                                  \
        uint32_t ea = b32_ea(c, in);                                            \
        a = rmem(c, ea, SZ); r = alu_calc(c, OP, SZ, a, b, &k);                 \
        if (OP != 7) wmem(c, ea, r, SZ);                                        \
    } else {                                                                    \
        a = rreg(c, in->rm, SZ); r = alu_calc(c, OP, SZ, a, b, &k);             \
        if (OP != 7) wreg(c, in->rm, r, SZ);                                    \
    }                                                                           \
    cc_commit(c, &k);                                                           \
}                                                                               \
static void alu_r_rm_##OP##_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)        \
{                                                                               \
    ccrec k; uint32_t r, a = rreg(c, in->reg, SZ);                             \
    uint32_t b = MEM ? rmem(c, b32_ea(c, in), SZ) : rreg(c, in->rm, SZ);        \
    r = alu_calc(c, OP, SZ, a, b, &k);                                          \
    if (OP != 7) wreg(c, in->reg, r, SZ);                                       \
    cc_commit(c, &k);                                                           \
}                                                                               \
static void alu_rm_i_##OP##_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)        \
{                                                                               \
    ccrec k; uint32_t a, r, b = in->imm & SZ_MASK(SZ);                          \
    if (MEM) {                                                                  \
        uint32_t ea = b32_ea(c, in);                                            \
        a = rmem(c, ea, SZ); r = alu_calc(c, OP, SZ, a, b, &k);                 \
        if (OP != 7) wmem(c, ea, r, SZ);                                        \
    } else {                                                                    \
        a = rreg(c, in->rm, SZ); r = alu_calc(c, OP, SZ, a, b, &k);             \
        if (OP != 7) wreg(c, in->rm, r, SZ);                                    \
    }                                                                           \
    cc_commit(c, &k);                                                           \
}

#define DEF_ALU_SZ(OP) DEF_ALU(OP,0,0) DEF_ALU(OP,0,1) DEF_ALU(OP,1,0) \
                       DEF_ALU(OP,1,1) DEF_ALU(OP,2,0) DEF_ALU(OP,2,1)
DEF_ALU_SZ(0) DEF_ALU_SZ(1) DEF_ALU_SZ(2) DEF_ALU_SZ(3)
DEF_ALU_SZ(4) DEF_ALU_SZ(5) DEF_ALU_SZ(6) DEF_ALU_SZ(7)

#define ALU_ROW(F, OP) { { F##_##OP##_0_0, F##_##OP##_0_1 }, \
                         { F##_##OP##_1_0, F##_##OP##_1_1 }, \
                         { F##_##OP##_2_0, F##_##OP##_2_1 } }
#define ALU_TABLE(F) { ALU_ROW(F,0), ALU_ROW(F,1), ALU_ROW(F,2), ALU_ROW(F,3), \
                       ALU_ROW(F,4), ALU_ROW(F,5), ALU_ROW(F,6), ALU_ROW(F,7) }

/* Generic "one handler per size and memory form" helpers. */
#define SZMEM_TABLE(F) { { F##_0_0, F##_0_1 }, { F##_1_0, F##_1_1 }, { F##_2_0, F##_2_1 } }
#define DEF_SZMEM(NAME) NAME(0,0) NAME(0,1) NAME(1,0) NAME(1,1) NAME(2,0) NAME(2,1)

/* rm operand read; *ea receives the address for memory operands */
#define RD_RM(SZ, MEM, eap) ((MEM) ? rmem(c, (*(eap) = b32_ea(c, in)), SZ) : rreg(c, in->rm, SZ))
#define WR_RM(SZ, MEM, ea, v) do { if (MEM) wmem(c, ea, v, SZ); else wreg(c, in->rm, v, SZ); } while (0)

/* ---- test ---------------------------------------------------------------- */

#define H_TEST(SZ, MEM)                                                         \
static void test_rm_r_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)              \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), r = a & rreg(c, in->reg, SZ);     \
    (void)ea; b32_set_cc(c, B32_CC_LOGIC | SZ, r, 0, 0);                        \
}                                                                               \
static void test_rm_i_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)              \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), r = a & in->imm & SZ_MASK(SZ);    \
    (void)ea; b32_set_cc(c, B32_CC_LOGIC | SZ, r, 0, 0);                        \
}
DEF_SZMEM(H_TEST)

/* ---- mov family ---------------------------------------------------------- */

#define H_MOV(SZ, MEM)                                                          \
static void mov_rm_r_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)               \
{                                                                               \
    uint32_t v = rreg(c, in->reg, SZ);                                          \
    if (MEM) wmem(c, b32_ea(c, in), v, SZ); else wreg(c, in->rm, v, SZ);        \
}                                                                               \
static void mov_r_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)               \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SZ, MEM, &ea); (void)ea;                         \
    wreg(c, in->reg, v, SZ);                                                    \
}                                                                               \
static void mov_rm_i_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)               \
{                                                                               \
    if (MEM) wmem(c, b32_ea(c, in), in->imm, SZ); else wreg(c, in->rm, in->imm, SZ); \
}
DEF_SZMEM(H_MOV)

/* movzx/movsx: SRC is the source size index (0 or 1), SZ the destination */
#define H_MOVX(SRC, SZ, MEM)                                                    \
static void movzx_##SRC##_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)          \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SRC, MEM, &ea); (void)ea;                        \
    wreg(c, in->reg, v, SZ);                                                    \
}                                                                               \
static void movsx_##SRC##_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)          \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SRC, MEM, &ea); (void)ea;                        \
    wreg(c, in->reg, sext(v, SRC), SZ);                                         \
}
H_MOVX(0,0,0) H_MOVX(0,0,1) H_MOVX(0,1,0) H_MOVX(0,1,1) H_MOVX(0,2,0) H_MOVX(0,2,1)
H_MOVX(1,0,0) H_MOVX(1,0,1) H_MOVX(1,1,0) H_MOVX(1,1,1) H_MOVX(1,2,0) H_MOVX(1,2,1)

static uint32_t lea_addr(const b32_cpu *c, const b32_insn *in)
{
    uint32_t a = in->disp + c->r[in->base] + (c->r[in->index] << in->scale);
    return in->asz16 ? (a & 0xFFFFu) : a;
}
static void lea_1(b32_cpu *c, const b32_insn *in) { b32_sreg16(c, in->reg, lea_addr(c, in)); }
static void lea_2(b32_cpu *c, const b32_insn *in) { c->r[in->reg] = lea_addr(c, in); }

#define H_XCHG(SZ, MEM)                                                         \
static void xchg_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                   \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), b = rreg(c, in->reg, SZ);         \
    WR_RM(SZ, MEM, ea, b);                                                      \
    wreg(c, in->reg, a, SZ);                                                    \
}                                                                               \
static void xadd_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                   \
{                                                                               \
    ccrec k; uint32_t ea = 0, d = RD_RM(SZ, MEM, &ea), s = rreg(c, in->reg, SZ);\
    uint32_t t = alu_calc(c, 0, SZ, d, s, &k);                                  \
    if (MEM) { wmem(c, ea, t, SZ); wreg(c, in->reg, d, SZ); }                   \
    else { wreg(c, in->reg, d, SZ); wreg(c, in->rm, t, SZ); }                   \
    cc_commit(c, &k);                                                           \
}                                                                               \
static void cmpxchg_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                \
{                                                                               \
    ccrec k; uint32_t ea = 0, d = RD_RM(SZ, MEM, &ea), acc = rreg(c, 0, SZ);    \
    alu_calc(c, 7, SZ, acc, d, &k);                                             \
    if (acc == d) { WR_RM(SZ, MEM, ea, rreg(c, in->reg, SZ)); }                 \
    else { if (MEM) wmem(c, ea, d, SZ); wreg(c, 0, d, SZ); }                    \
    cc_commit(c, &k);                                                           \
}
DEF_SZMEM(H_XCHG)

static void cmpxchg8b(b32_cpu *c, const b32_insn *in)
{
    uint32_t ea = b32_ea(c, in);
    uint64_t m = b32_rd64(c, ea);
    uint64_t dx = (uint64_t)c->r[B32_EDX] << 32 | c->r[B32_EAX];
    uint32_t st = b32_flags_status(c);
    if (m == dx) {
        b32_wr64(c, ea, (uint64_t)c->r[B32_ECX] << 32 | c->r[B32_EBX]);
        st |= B32_FLAG_ZF;
    } else {
        b32_wr64(c, ea, m);
        c->r[B32_EAX] = (uint32_t)m;
        c->r[B32_EDX] = (uint32_t)(m >> 32);
        st &= ~(uint32_t)B32_FLAG_ZF;
    }
    b32_set_status(c, st);
}

static void bswap(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = c->r[in->reg];
    if (in->osz == 2) {
        /* Undefined by the manuals; current hardware clears the low word. */
        c->r[in->reg] = v & 0xFFFF0000u;
        return;
    }
    c->r[in->reg] = (v >> 24) | ((v >> 8) & 0xFF00u) | ((v << 8) & 0xFF0000u) | (v << 24);
}

/* ---- inc / dec ----------------------------------------------------------- */

#define H_INCDEC(SZ, MEM)                                                       \
static void inc_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                 \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), r = (a + 1) & SZ_MASK(SZ);        \
    uint32_t cf = b32_get_cf(c);                                                \
    WR_RM(SZ, MEM, ea, r);                                                      \
    b32_set_cc(c, B32_CC_INC | SZ, r, a, 1); c->cc_cf = cf;                     \
}                                                                               \
static void dec_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                 \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), r = (a - 1) & SZ_MASK(SZ);        \
    uint32_t cf = b32_get_cf(c);                                                \
    WR_RM(SZ, MEM, ea, r);                                                      \
    b32_set_cc(c, B32_CC_DEC | SZ, r, a, 1); c->cc_cf = cf;                     \
}
DEF_SZMEM(H_INCDEC)

#define H_INCDEC_R(SZ)                                                          \
static void inc_r_##SZ(b32_cpu *c, const b32_insn *in)                          \
{                                                                               \
    uint32_t a = rreg(c, in->reg, SZ), r = (a + 1) & SZ_MASK(SZ);               \
    uint32_t cf = b32_get_cf(c);                                                \
    wreg(c, in->reg, r, SZ);                                                    \
    b32_set_cc(c, B32_CC_INC | SZ, r, a, 1); c->cc_cf = cf;                     \
}                                                                               \
static void dec_r_##SZ(b32_cpu *c, const b32_insn *in)                          \
{                                                                               \
    uint32_t a = rreg(c, in->reg, SZ), r = (a - 1) & SZ_MASK(SZ);               \
    uint32_t cf = b32_get_cf(c);                                                \
    wreg(c, in->reg, r, SZ);                                                    \
    b32_set_cc(c, B32_CC_DEC | SZ, r, a, 1); c->cc_cf = cf;                     \
}
H_INCDEC_R(1) H_INCDEC_R(2)

/* ---- group 3: not neg mul imul div idiv ---------------------------------- */

static void do_mul(b32_cpu *c, unsigned sz, uint32_t v, int sgn)
{
    uint32_t st = 0, hi_nz;
    if (sz == 0) {
        uint32_t al = c->r[0] & 0xFF, p;
        if (sgn) {
            int32_t sp = (int32_t)(int8_t)al * (int32_t)(int8_t)v;
            p = (uint32_t)sp & 0xFFFF;
            hi_nz = sp != (int32_t)(int8_t)sp;
        } else {
            p = al * (v & 0xFF);
            hi_nz = (p >> 8) != 0;
        }
        b32_sreg16(c, 0, p);
        st = szp(p, 0);
    } else if (sz == 1) {
        uint32_t ax = c->r[0] & 0xFFFF, p;
        if (sgn) {
            int32_t sp = (int32_t)(int16_t)ax * (int32_t)(int16_t)v;
            p = (uint32_t)sp;
            hi_nz = sp != (int32_t)(int16_t)sp;
        } else {
            p = ax * (v & 0xFFFF);
            hi_nz = (p >> 16) != 0;
        }
        b32_sreg16(c, 0, p);
        b32_sreg16(c, 2, p >> 16);
        st = szp(p, 1);
    } else {
        uint64_t p;
        if (sgn) {
            int64_t sp = (int64_t)(int32_t)c->r[0] * (int64_t)(int32_t)v;
            p = (uint64_t)sp;
            hi_nz = sp != (int64_t)(int32_t)sp;
        } else {
            p = (uint64_t)c->r[0] * v;
            hi_nz = (p >> 32) != 0;
        }
        c->r[0] = (uint32_t)p;
        c->r[2] = (uint32_t)(p >> 32);
        st = szp((uint32_t)p, 2);
    }
    if (hi_nz) st |= B32_FLAG_CF | B32_FLAG_OF;
    b32_set_status(c, st);
}

static void do_div(b32_cpu *c, unsigned sz, uint32_t v, int sgn)
{
    if (sz == 0) {
        uint32_t ax = c->r[0] & 0xFFFF;
        v &= 0xFF;
        if (v == 0) b32_raise(c, B32_EXIT_DE);
        if (sgn) {
            int32_t n = (int16_t)ax, d = (int8_t)v, q = n / d, r = n % d;
            if (q > 127 || q < -128) b32_raise(c, B32_EXIT_DE);
            b32_sreg8(c, 0, (uint32_t)q);
            b32_sreg8(c, 4, (uint32_t)r);
        } else {
            uint32_t q = ax / v, r = ax % v;
            if (q > 0xFF) b32_raise(c, B32_EXIT_DE);
            b32_sreg8(c, 0, q);
            b32_sreg8(c, 4, r);
        }
    } else if (sz == 1) {
        uint32_t n = (c->r[2] & 0xFFFF) << 16 | (c->r[0] & 0xFFFF);
        v &= 0xFFFF;
        if (v == 0) b32_raise(c, B32_EXIT_DE);
        if (sgn) {
            int32_t sn = (int32_t)n, d = (int16_t)v, q, r;
            if (d == -1) {
                if (sn == INT32_MIN) b32_raise(c, B32_EXIT_DE);
                q = -sn; r = 0;
            } else { q = sn / d; r = sn % d; }
            if (q > 32767 || q < -32768) b32_raise(c, B32_EXIT_DE);
            b32_sreg16(c, 0, (uint32_t)q);
            b32_sreg16(c, 2, (uint32_t)r);
        } else {
            uint32_t q = n / v, r = n % v;
            if (q > 0xFFFF) b32_raise(c, B32_EXIT_DE);
            b32_sreg16(c, 0, q);
            b32_sreg16(c, 2, r);
        }
    } else {
        uint64_t n = (uint64_t)c->r[2] << 32 | c->r[0];
        if (v == 0) b32_raise(c, B32_EXIT_DE);
        if (sgn) {
            int64_t sn = (int64_t)n, d = (int32_t)v, q, r;
            if (d == -1) {
                if (sn == INT64_MIN) b32_raise(c, B32_EXIT_DE);
                q = -sn; r = 0;
            } else { q = sn / d; r = sn % d; }
            if (q > INT32_MAX || q < INT32_MIN) b32_raise(c, B32_EXIT_DE);
            c->r[0] = (uint32_t)q;
            c->r[2] = (uint32_t)r;
        } else {
            uint64_t q = n / v, r = n % v;
            if (q > 0xFFFFFFFFu) b32_raise(c, B32_EXIT_DE);
            c->r[0] = (uint32_t)q;
            c->r[2] = (uint32_t)r;
        }
    }
    /* All six status flags are undefined after div; they are left alone. */
}

#define H_GRP3(SZ, MEM)                                                         \
static void grp3_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                   \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea);                                   \
    switch (in->op) {                                                           \
    case 2: WR_RM(SZ, MEM, ea, ~a & SZ_MASK(SZ)); break;                         \
    case 3: { uint32_t r = (0u - a) & SZ_MASK(SZ);                              \
              WR_RM(SZ, MEM, ea, r);                                            \
              b32_set_cc(c, B32_CC_SUB | SZ, r, 0, a); break; }                 \
    case 4: do_mul(c, SZ, a, 0); break;                                         \
    case 5: do_mul(c, SZ, a, 1); break;                                         \
    case 6: do_div(c, SZ, a, 0); break;                                         \
    default: do_div(c, SZ, a, 1); break;                                        \
    }                                                                           \
}
DEF_SZMEM(H_GRP3)

/* imul Gv, Ev (op 0) and imul Gv, Ev, imm (op 1) */
#define H_IMUL2(SZ, MEM)                                                        \
static void imul2_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                  \
{                                                                               \
    uint32_t ea = 0, b = RD_RM(SZ, MEM, &ea), st;                               \
    int64_t x = (int32_t)sext(b, SZ), y, p;                                     \
    uint32_t r;                                                                 \
    (void)ea;                                                                   \
    y = in->op ? (int32_t)sext(in->imm & SZ_MASK(SZ), SZ)                        \
               : (int32_t)sext(rreg(c, in->reg, SZ), SZ);                       \
    p = x * y;                                                                  \
    r = (uint32_t)p & SZ_MASK(SZ);                                              \
    wreg(c, in->reg, r, SZ);                                                    \
    st = szp(r, SZ);                                                            \
    if (p != (int64_t)(int32_t)sext(r, SZ)) st |= B32_FLAG_CF | B32_FLAG_OF;    \
    b32_set_status(c, st);                                                      \
}
DEF_SZMEM(H_IMUL2)

/* ---- shifts and rotates -------------------------------------------------- */

/* kind: 0 rol 1 ror 2 rcl 3 rcr 4 shl 5 shr 6 sal(=shl) 7 sar.
 * Returns the result and updates *st (status flags) when count != 0. */
static uint32_t do_shift(unsigned kind, unsigned sz, uint32_t v, unsigned cnt, uint32_t *st)
{
    const unsigned bits = SZ_BITS(sz);
    const uint32_t mask = SZ_MASK(sz);
    uint32_t r, cf, of, f = *st;
    v &= mask;
    cnt &= 0x1F;
    if (cnt == 0) return v;
    switch (kind) {
    case 0: { /* rol */
        unsigned n = cnt % bits;
        r = n ? ((v << n) | (v >> (bits - n))) & mask : v;
        cf = r & 1;
        of = ((r >> (bits - 1)) ^ cf) & 1;
        *st = (f & ~(uint32_t)(B32_FLAG_CF | B32_FLAG_OF)) | cf | (of << 11);
        return r;
    }
    case 1: { /* ror */
        unsigned n = cnt % bits;
        r = n ? ((v >> n) | (v << (bits - n))) & mask : v;
        cf = (r >> (bits - 1)) & 1;
        of = ((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1;
        *st = (f & ~(uint32_t)(B32_FLAG_CF | B32_FLAG_OF)) | cf | (of << 11);
        return r;
    }
    case 2: case 3: { /* rcl, rcr through CF: a (bits+1)-bit rotate */
        unsigned n = sz == 2 ? cnt : cnt % (bits + 1);
        uint64_t wmask = ((uint64_t)1 << (bits + 1)) - 1;
        uint64_t t = ((uint64_t)(f & 1) << bits) | v;
        if (n == 0) return v;
        if (kind == 2) t = ((t << n) | (t >> (bits + 1 - n))) & wmask;
        else           t = ((t >> n) | (t << (bits + 1 - n))) & wmask;
        r = (uint32_t)t & mask;
        cf = (uint32_t)(t >> bits) & 1;
        if (kind == 2) of = ((r >> (bits - 1)) ^ cf) & 1;
        else           of = ((r >> (bits - 1)) ^ (r >> (bits - 2))) & 1;
        *st = (f & ~(uint32_t)(B32_FLAG_CF | B32_FLAG_OF)) | cf | (of << 11);
        return r;
    }
    case 4: case 6: /* shl */
        r = (v << cnt) & mask;
        cf = cnt <= bits ? (v >> (bits - cnt)) & 1 : 0;
        of = ((r >> (bits - 1)) ^ cf) & 1;
        break;
    case 5: /* shr */
        r = cnt < 32 ? v >> cnt : 0;
        cf = (v >> (cnt - 1)) & 1;
        of = (v >> (bits - 1)) & 1;
        break;
    default: { /* sar */
        int32_t sv = (int32_t)sext(v, sz);
        r = (uint32_t)(sv >> cnt) & mask;
        cf = (uint32_t)(sv >> (cnt - 1)) & 1;
        of = 0;
        break;
    }
    }
    *st = szp(r, sz) | cf | (of << 11);
    return r;
}

#define H_SHIFT(SZ, MEM)                                                        \
static void shift_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                  \
{                                                                               \
    uint32_t ea = 0, a = RD_RM(SZ, MEM, &ea), st, r;                            \
    unsigned cnt = (in->imm2 ? c->r[B32_ECX] : in->imm) & 0x1F;                 \
    if (cnt == 0) { (void)ea; return; }                                         \
    st = b32_flags_status(c);                                                   \
    r = do_shift(in->op, SZ, a, cnt, &st);                                      \
    WR_RM(SZ, MEM, ea, r);                                                      \
    b32_set_status(c, st);                                                      \
}
DEF_SZMEM(H_SHIFT)

/* shld (op 0) / shrd (op 1): rm is the destination, reg the fill source */
#define H_SHLD(SZ, MEM)                                                         \
static void shld_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                   \
{                                                                               \
    const unsigned bits = SZ_BITS(SZ);                                          \
    uint32_t ea = 0, d = RD_RM(SZ, MEM, &ea), s = rreg(c, in->reg, SZ), r, cf;  \
    unsigned cnt = (in->imm2 ? c->r[B32_ECX] : in->imm) & 0x1F;                 \
    uint64_t t;                                                                 \
    if (cnt == 0) { (void)ea; return; }                                         \
    if (in->op == 0) {                                                          \
        if (bits == 32) {                                                       \
            r = (d << cnt) | (s >> ((32 - cnt) & 31));                          \
            cf = (d >> ((32 - cnt) & 31)) & 1;                                  \
        } else {                                                                \
            t = ((uint64_t)d << 16 | s) << cnt;                                 \
            r = (uint32_t)(t >> 16) & 0xFFFFu;                                  \
            cf = (uint32_t)(t >> 32) & 1;                                       \
        }                                                                       \
    } else {                                                                    \
        t = (uint64_t)s << bits | d;                                            \
        r = (uint32_t)(t >> cnt) & SZ_MASK(SZ);                                 \
        cf = (uint32_t)(t >> (cnt - 1)) & 1;                                    \
    }                                                                           \
    WR_RM(SZ, MEM, ea, r);                                                      \
    b32_set_status(c, szp(r, SZ) | cf |                                         \
                   ((((r ^ d) >> (bits - 1)) & 1) << 11));                      \
}
H_SHLD(1,0) H_SHLD(1,1) H_SHLD(2,0) H_SHLD(2,1)

/* ---- bit tests ----------------------------------------------------------- */

static uint32_t bt_apply(unsigned op, uint32_t v, uint32_t bit)
{
    switch (op) {
    case 1: return v | (1u << bit);
    case 2: return v & ~(1u << bit);
    case 3: return v ^ (1u << bit);
    default: return v;
    }
}

#define H_BT(SZ, MEM)                                                           \
static void bt_rm_r_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                \
{                                                                               \
    const unsigned bits = SZ_BITS(SZ);                                          \
    uint32_t off = rreg(c, in->reg, SZ), bit, v, ea = 0;                        \
    if (MEM) {                                                                  \
        int32_t so = (int32_t)sext(off, SZ);                                    \
        /* floor division so negative offsets reach lower addresses */          \
        int32_t unit = so >= 0 ? so / (int32_t)bits                             \
                               : -(int32_t)(((uint32_t)(-(so + 1))) / bits) - 1;\
        ea = b32_ea(c, in) + (uint32_t)unit * SZ_BYTES(SZ);                     \
        bit = (uint32_t)so & (bits - 1);                                        \
        v = rmem(c, ea, SZ);                                                    \
    } else {                                                                    \
        bit = off & (bits - 1);                                                 \
        v = rreg(c, in->rm, SZ);                                                \
    }                                                                           \
    {                                                                           \
        uint32_t st = b32_flags_status(c);                                      \
        st = (st & ~(uint32_t)B32_FLAG_CF) | ((v >> bit) & 1);                  \
        if (in->op) WR_RM(SZ, MEM, ea, bt_apply(in->op, v, bit));               \
        b32_set_status(c, st);                                                  \
    }                                                                           \
}                                                                               \
static void bt_rm_i_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SZ, MEM, &ea);                                   \
    uint32_t bit = in->imm & (SZ_BITS(SZ) - 1);                                 \
    uint32_t st = b32_flags_status(c);                                          \
    st = (st & ~(uint32_t)B32_FLAG_CF) | ((v >> bit) & 1);                      \
    if (in->op) WR_RM(SZ, MEM, ea, bt_apply(in->op, v, bit));                   \
    b32_set_status(c, st);                                                      \
}
H_BT(1,0) H_BT(1,1) H_BT(2,0) H_BT(2,1)

#define H_BSF(SZ, MEM)                                                          \
static void bsf_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                    \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SZ, MEM, &ea), st = b32_flags_status(c);         \
    (void)ea;                                                                   \
    if (v == 0) { b32_set_status(c, st | B32_FLAG_ZF); return; }                \
    {                                                                           \
        uint32_t i = 0;                                                         \
        if (in->op == 0) { while (!((v >> i) & 1)) i++; }                       \
        else { i = SZ_BITS(SZ) - 1; while (!((v >> i) & 1)) i--; }             \
        wreg(c, in->reg, i, SZ);                                                \
    }                                                                           \
    b32_set_status(c, st & ~(uint32_t)B32_FLAG_ZF);                             \
}
H_BSF(1,0) H_BSF(1,1) H_BSF(2,0) H_BSF(2,1)

static void setcc_0(b32_cpu *c, const b32_insn *in) { b32_sreg8(c, in->rm, (uint32_t)b32_cond(c, in->op)); }
static void setcc_1(b32_cpu *c, const b32_insn *in) { b32_wr8(c, b32_ea(c, in), (uint32_t)b32_cond(c, in->op)); }

#define H_CMOV(SZ, MEM)                                                         \
static void cmov_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                   \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SZ, MEM, &ea); (void)ea;                         \
    if (b32_cond(c, in->op)) wreg(c, in->reg, v, SZ);                           \
}
H_CMOV(1,0) H_CMOV(1,1) H_CMOV(2,0) H_CMOV(2,1)

/* ---- stack --------------------------------------------------------------- */

B32_INLINE void push_v(b32_cpu *c, uint32_t v, unsigned sz)
{
    uint32_t sp = c->r[B32_ESP] - SZ_BYTES(sz);
    wmem(c, sp + c->seg_base[B32_SS], v, sz);
    c->r[B32_ESP] = sp;
}
B32_INLINE uint32_t peek_v(b32_cpu *c, uint32_t off, unsigned sz)
{
    return rmem(c, c->r[B32_ESP] + off + c->seg_base[B32_SS], sz);
}

static void push_r_1(b32_cpu *c, const b32_insn *in) { push_v(c, c->r[in->reg] & 0xFFFF, 1); }
static void push_r_2(b32_cpu *c, const b32_insn *in) { push_v(c, c->r[in->reg], 2); }
static void pop_r_1(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = peek_v(c, 0, 1);
    c->r[B32_ESP] += 2;
    b32_sreg16(c, in->reg, v);
}
static void pop_r_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = peek_v(c, 0, 2);
    c->r[B32_ESP] += 4;
    c->r[in->reg] = v;
}
static void push_i_1(b32_cpu *c, const b32_insn *in) { push_v(c, in->imm, 1); }
static void push_i_2(b32_cpu *c, const b32_insn *in) { push_v(c, in->imm, 2); }

#define H_PUSHRM(SZ, MEM)                                                       \
static void push_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                \
{                                                                               \
    uint32_t ea = 0, v = RD_RM(SZ, MEM, &ea); (void)ea;                         \
    push_v(c, v, SZ);                                                           \
}                                                                               \
static void pop_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                 \
{                                                                               \
    uint32_t v = peek_v(c, 0, SZ);                                              \
    if (MEM) {                                                                  \
        /* an ESP base is taken after the increment */                          \
        uint32_t ea = b32_ea(c, in) + (in->base == B32_ESP ? SZ_BYTES(SZ) : 0); \
        wmem(c, ea, v, SZ);                                                     \
        c->r[B32_ESP] += SZ_BYTES(SZ);                                          \
    } else {                                                                    \
        c->r[B32_ESP] += SZ_BYTES(SZ);                                          \
        wreg(c, in->rm, v, SZ);                                                 \
    }                                                                           \
}
H_PUSHRM(1,0) H_PUSHRM(1,1) H_PUSHRM(2,0) H_PUSHRM(2,1)

static void pusha_sz(b32_cpu *c, unsigned sz)
{
    uint32_t n = SZ_BYTES(sz), sp = c->r[B32_ESP], base = c->seg_base[B32_SS];
    unsigned i;
    b32_probe_write(c, sp - 8 * n + base, 8 * n);
    for (i = 0; i < 8; i++) wmem(c, sp - (i + 1) * n + base, c->r[i], sz);
    c->r[B32_ESP] = sp - 8 * n;
}
static void popa_sz(b32_cpu *c, unsigned sz)
{
    uint32_t n = SZ_BYTES(sz), sp = c->r[B32_ESP], base = c->seg_base[B32_SS], v[8];
    unsigned i;
    b32_probe_read(c, sp + base, 8 * n);
    for (i = 0; i < 8; i++) v[7 - i] = rmem(c, sp + i * n + base, sz);
    for (i = 0; i < 8; i++) if (i != B32_ESP) wreg(c, i, v[i], sz);
    c->r[B32_ESP] = sp + 8 * n;
}
static void pusha_1(b32_cpu *c, const b32_insn *in) { (void)in; pusha_sz(c, 1); }
static void pusha_2(b32_cpu *c, const b32_insn *in) { (void)in; pusha_sz(c, 2); }
static void popa_1(b32_cpu *c, const b32_insn *in) { (void)in; popa_sz(c, 1); }
static void popa_2(b32_cpu *c, const b32_insn *in) { (void)in; popa_sz(c, 2); }

/* Flags a user-mode popf may change. TF is accepted but not acted on and
 * is dropped so the guest never believes it is being single-stepped. */
#define POPF_MASK (B32_FLAGS_STATUS | B32_FLAG_DF | B32_FLAG_NT | B32_FLAG_AC | B32_FLAG_ID)

static void pushf_1(b32_cpu *c, const b32_insn *in) { (void)in; push_v(c, b32_get_eflags_full(c) & 0xFFFF, 1); }
static void pushf_2(b32_cpu *c, const b32_insn *in) { (void)in; push_v(c, b32_get_eflags_full(c), 2); }
static void popf_sz(b32_cpu *c, unsigned sz)
{
    uint32_t v = peek_v(c, 0, sz), mask = POPF_MASK;
    if (sz == 1) mask &= 0xFFFF;
    c->r[B32_ESP] += SZ_BYTES(sz);
    c->eflags = (b32_get_eflags_full(c) & ~mask) | (v & mask);
    c->cc_op = B32_CC_EAGER;
}
static void popf_1(b32_cpu *c, const b32_insn *in) { (void)in; popf_sz(c, 1); }
static void popf_2(b32_cpu *c, const b32_insn *in) { (void)in; popf_sz(c, 2); }

/* push/pop of a segment register: in->reg is the segment index. A 32-bit
 * push stores only the 16-bit selector, as current processors do. */
static void push_seg_1(b32_cpu *c, const b32_insn *in) { push_v(c, c->seg_sel[in->reg], 1); }
static void push_seg_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t sp = c->r[B32_ESP] - 4;
    b32_wr16(c, sp + c->seg_base[B32_SS], c->seg_sel[in->reg]);
    c->r[B32_ESP] = sp;
}
static void pop_seg_1(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = peek_v(c, 0, 1);
    c->r[B32_ESP] += 2;
    c->seg_sel[in->reg] = (uint16_t)v;
}
static void pop_seg_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = peek_v(c, 0, 1);
    c->r[B32_ESP] += 4;
    c->seg_sel[in->reg] = (uint16_t)v;
}
static void mov_rm_seg_0(b32_cpu *c, const b32_insn *in)
{
    uint32_t v = c->seg_sel[in->reg];
    if (in->osz == 2) c->r[in->rm] = v; else b32_sreg16(c, in->rm, v);
}
static void mov_rm_seg_1(b32_cpu *c, const b32_insn *in) { b32_wr16(c, b32_ea(c, in), c->seg_sel[in->reg]); }
static void mov_seg_rm_0(b32_cpu *c, const b32_insn *in) { c->seg_sel[in->reg] = (uint16_t)c->r[in->rm]; }
static void mov_seg_rm_1(b32_cpu *c, const b32_insn *in) { c->seg_sel[in->reg] = (uint16_t)b32_rd16(c, b32_ea(c, in)); }

static void enter_sz(b32_cpu *c, const b32_insn *in, unsigned sz)
{
    uint32_t n = SZ_BYTES(sz), base = c->seg_base[B32_SS];
    uint32_t size = in->imm & 0xFFFF, level = in->imm2 & 31;
    uint32_t sp = c->r[B32_ESP], bp = c->r[B32_EBP], frame;
    sp -= n;
    wmem(c, sp + base, bp, sz);
    frame = sp;
    if (level > 0) {
        uint32_t i;
        for (i = 1; i < level; i++) {
            bp -= n;
            sp -= n;
            wmem(c, sp + base, rmem(c, bp + base, sz), sz);
        }
        sp -= n;
        wmem(c, sp + base, frame, sz);
    }
    sp -= size;
    if (sz == 1) b32_sreg16(c, B32_EBP, frame); else c->r[B32_EBP] = frame;
    c->r[B32_ESP] = sp;
}
static void enter_1(b32_cpu *c, const b32_insn *in) { enter_sz(c, in, 1); }
static void enter_2(b32_cpu *c, const b32_insn *in) { enter_sz(c, in, 2); }
static void leave_1(b32_cpu *c, const b32_insn *in)
{
    uint32_t bp = c->r[B32_EBP], v = rmem(c, bp + c->seg_base[B32_SS], 1);
    (void)in;
    c->r[B32_ESP] = bp + 2;
    b32_sreg16(c, B32_EBP, v);
}
static void leave_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t bp = c->r[B32_EBP], v = b32_rd32(c, bp + c->seg_base[B32_SS]);
    (void)in;
    c->r[B32_ESP] = bp + 4;
    c->r[B32_EBP] = v;
}

/* ---- control transfer ---------------------------------------------------- */

static void jcc(b32_cpu *c, const b32_insn *in)
{
    c->eip = b32_cond(c, in->op) ? in->imm : in->addr + in->len;
}
static void jmp(b32_cpu *c, const b32_insn *in) { c->eip = in->imm; }

#define H_JMPRM(SZ, MEM)                                                        \
static void jmp_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                 \
{                                                                               \
    uint32_t ea = 0, t = RD_RM(SZ, MEM, &ea); (void)ea;                         \
    c->eip = t;                                                                 \
}                                                                               \
static void call_rm_##SZ##_##MEM(b32_cpu *c, const b32_insn *in)                \
{                                                                               \
    uint32_t ea = 0, t = RD_RM(SZ, MEM, &ea); (void)ea;                         \
    push_v(c, (in->addr + in->len) & SZ_MASK(SZ), SZ);                          \
    c->eip = t;                                                                 \
}
H_JMPRM(1,0) H_JMPRM(1,1) H_JMPRM(2,0) H_JMPRM(2,1)

static void call_1(b32_cpu *c, const b32_insn *in) { push_v(c, (in->addr + in->len) & 0xFFFF, 1); c->eip = in->imm; }
static void call_2(b32_cpu *c, const b32_insn *in) { push_v(c, in->addr + in->len, 2); c->eip = in->imm; }
static void ret_1(b32_cpu *c, const b32_insn *in)
{
    uint32_t t = peek_v(c, 0, 1);
    c->r[B32_ESP] += 2 + in->imm;
    c->eip = t;
}
static void ret_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t t = peek_v(c, 0, 2);
    c->r[B32_ESP] += 4 + in->imm;
    c->eip = t;
}

static void loop_h(b32_cpu *c, const b32_insn *in)
{
    uint32_t next = in->addr + in->len, cx, take;
    if (in->asz16) cx = c->r[B32_ECX] & 0xFFFF; else cx = c->r[B32_ECX];
    if (in->op == 3) { /* jecxz */
        c->eip = cx == 0 ? in->imm : next;
        return;
    }
    cx = in->asz16 ? (cx - 1) & 0xFFFF : cx - 1;
    if (in->asz16) b32_sreg16(c, B32_ECX, cx); else c->r[B32_ECX] = cx;
    take = cx != 0;
    if (in->op == 0) take = take && !b32_cond(c, 4);      /* loopne */
    else if (in->op == 1) take = take && b32_cond(c, 4);  /* loope  */
    c->eip = take ? in->imm : next;
}

/* ---- string instructions ------------------------------------------------- */

B32_INLINE uint32_t idx_get(const b32_cpu *c, unsigned r, int a16)
{
    return a16 ? c->r[r] & 0xFFFF : c->r[r];
}
B32_INLINE void idx_set(b32_cpu *c, unsigned r, uint32_t v, int a16)
{
    if (a16) b32_sreg16(c, r, v); else c->r[r] = v;
}

/* Fast forward fill/copy for rep stos/movs when every page in the range is
 * plain writable memory. Returns 1 if it handled the whole operation. */
static int range_plain(const b32_cpu *c, uint32_t a, uint64_t len, uint8_t need, uint8_t forbid)
{
    uint64_t x, end = (uint64_t)a + len;
    if (end > ((uint64_t)1 << 32)) return 0;
    for (x = a & ~0xFFFull; x < end; x += 0x1000) {
        uint8_t f = c->pflags[x >> 12];
        if ((f & need) != need || (f & forbid)) return 0;
    }
    return 1;
}

#define H_STR(SZ)                                                               \
static void movs_##SZ(b32_cpu *c, const b32_insn *in)                           \
{                                                                               \
    const int a16 = in->asz16;                                                  \
    const uint32_t n = SZ_BYTES(SZ), sb = c->seg_base[in->seg], db = c->seg_base[B32_ES]; \
    const uint32_t step = (c->eflags & B32_FLAG_DF) ? (uint32_t)-(int32_t)n : n;\
    uint32_t cnt = in->rep ? idx_get(c, B32_ECX, a16) : 1;                      \
    if (in->rep && !a16 && step == n && cnt > 8) {                              \
        uint32_t s = c->r[B32_ESI] + sb, d = c->r[B32_EDI] + db;                \
        uint64_t len = (uint64_t)cnt * n;                                       \
        if ((d + len <= s || d <= s || s + len <= d) &&                         \
            range_plain(c, s, len, B32_PF_R, 0) &&                              \
            range_plain(c, d, len, B32_PF_W, B32_PF_CODE)) {                    \
            memmove(c->mbase + d, c->mbase + s, (size_t)len);                   \
            c->r[B32_ESI] += (uint32_t)len; c->r[B32_EDI] += (uint32_t)len;     \
            c->r[B32_ECX] = 0;                                                  \
            return;                                                             \
        }                                                                       \
    }                                                                           \
    while (cnt) {                                                               \
        uint32_t si = idx_get(c, B32_ESI, a16), di = idx_get(c, B32_EDI, a16);  \
        wmem(c, di + db, rmem(c, si + sb, SZ), SZ);                             \
        idx_set(c, B32_ESI, si + step, a16);                                    \
        idx_set(c, B32_EDI, di + step, a16);                                    \
        cnt--;                                                                  \
        if (in->rep) idx_set(c, B32_ECX, cnt, a16);                             \
    }                                                                           \
}                                                                               \
static void stos_##SZ(b32_cpu *c, const b32_insn *in)                           \
{                                                                               \
    const int a16 = in->asz16;                                                  \
    const uint32_t n = SZ_BYTES(SZ), db = c->seg_base[B32_ES];                  \
    const uint32_t step = (c->eflags & B32_FLAG_DF) ? (uint32_t)-(int32_t)n : n;\
    const uint32_t v = rreg(c, B32_EAX, SZ);                                    \
    uint32_t cnt = in->rep ? idx_get(c, B32_ECX, a16) : 1;                      \
    if (in->rep && !a16 && step == n && cnt > 8) {                              \
        uint32_t d = c->r[B32_EDI] + db;                                        \
        uint64_t len = (uint64_t)cnt * n;                                       \
        if (range_plain(c, d, len, B32_PF_W, B32_PF_CODE)) {                    \
            uint8_t *p = c->mbase + d; uint32_t i;                              \
            if (SZ == 0) memset(p, (int)v, cnt);                                \
            else for (i = 0; i < cnt; i++) memcpy(p + (size_t)i * n, &v, n);    \
            c->r[B32_EDI] += (uint32_t)len;                                     \
            c->r[B32_ECX] = 0;                                                  \
            return;                                                             \
        }                                                                       \
    }                                                                           \
    while (cnt) {                                                               \
        uint32_t di = idx_get(c, B32_EDI, a16);                                 \
        wmem(c, di + db, v, SZ);                                                \
        idx_set(c, B32_EDI, di + step, a16);                                    \
        cnt--;                                                                  \
        if (in->rep) idx_set(c, B32_ECX, cnt, a16);                             \
    }                                                                           \
}                                                                               \
static void lods_##SZ(b32_cpu *c, const b32_insn *in)                           \
{                                                                               \
    const int a16 = in->asz16;                                                  \
    const uint32_t n = SZ_BYTES(SZ), sb = c->seg_base[in->seg];                 \
    const uint32_t step = (c->eflags & B32_FLAG_DF) ? (uint32_t)-(int32_t)n : n;\
    uint32_t cnt = in->rep ? idx_get(c, B32_ECX, a16) : 1;                      \
    while (cnt) {                                                               \
        uint32_t si = idx_get(c, B32_ESI, a16);                                 \
        wreg(c, B32_EAX, rmem(c, si + sb, SZ), SZ);                             \
        idx_set(c, B32_ESI, si + step, a16);                                    \
        cnt--;                                                                  \
        if (in->rep) idx_set(c, B32_ECX, cnt, a16);                             \
    }                                                                           \
}                                                                               \
static void cmps_##SZ(b32_cpu *c, const b32_insn *in)                           \
{                                                                               \
    const int a16 = in->asz16;                                                  \
    const uint32_t n = SZ_BYTES(SZ), sb = c->seg_base[in->seg], db = c->seg_base[B32_ES]; \
    const uint32_t step = (c->eflags & B32_FLAG_DF) ? (uint32_t)-(int32_t)n : n;\
    uint32_t cnt = in->rep ? idx_get(c, B32_ECX, a16) : 1;                      \
    while (cnt) {                                                               \
        uint32_t si = idx_get(c, B32_ESI, a16), di = idx_get(c, B32_EDI, a16);  \
        uint32_t a = rmem(c, si + sb, SZ), b = rmem(c, di + db, SZ);            \
        ccrec k; uint32_t r = alu_calc(c, 7, SZ, a, b, &k);                     \
        cc_commit(c, &k);                                                       \
        idx_set(c, B32_ESI, si + step, a16);                                    \
        idx_set(c, B32_EDI, di + step, a16);                                    \
        cnt--;                                                                  \
        if (!in->rep) break;                                                    \
        idx_set(c, B32_ECX, cnt, a16);                                          \
        if ((in->rep == 1) != (r == 0)) break;                                  \
    }                                                                           \
}                                                                               \
static void scas_##SZ(b32_cpu *c, const b32_insn *in)                           \
{                                                                               \
    const int a16 = in->asz16;                                                  \
    const uint32_t n = SZ_BYTES(SZ), db = c->seg_base[B32_ES];                  \
    const uint32_t step = (c->eflags & B32_FLAG_DF) ? (uint32_t)-(int32_t)n : n;\
    const uint32_t a = rreg(c, B32_EAX, SZ);                                    \
    uint32_t cnt = in->rep ? idx_get(c, B32_ECX, a16) : 1;                      \
    while (cnt) {                                                               \
        uint32_t di = idx_get(c, B32_EDI, a16);                                 \
        uint32_t b = rmem(c, di + db, SZ);                                      \
        ccrec k; uint32_t r = alu_calc(c, 7, SZ, a, b, &k);                     \
        cc_commit(c, &k);                                                       \
        idx_set(c, B32_EDI, di + step, a16);                                    \
        cnt--;                                                                  \
        if (!in->rep) break;                                                    \
        idx_set(c, B32_ECX, cnt, a16);                                          \
        if ((in->rep == 1) != (r == 0)) break;                                  \
    }                                                                           \
}
H_STR(0) H_STR(1) H_STR(2)

/* ---- small register/immediate forms -------------------------------------- */

static uint32_t moffs_addr(const b32_cpu *c, const b32_insn *in)
{
    return (in->asz16 ? in->disp & 0xFFFF : in->disp) + c->seg_base[in->seg];
}
#define H_SMALL(SZ)                                                             \
static void moffs_ld_##SZ(b32_cpu *c, const b32_insn *in) { wreg(c, B32_EAX, rmem(c, moffs_addr(c, in), SZ), SZ); } \
static void moffs_st_##SZ(b32_cpu *c, const b32_insn *in) { wmem(c, moffs_addr(c, in), rreg(c, B32_EAX, SZ), SZ); } \
static void mov_r_i_##SZ(b32_cpu *c, const b32_insn *in) { wreg(c, in->reg, in->imm, SZ); }
H_SMALL(0) H_SMALL(1) H_SMALL(2)

static void xchg_eax_1(b32_cpu *c, const b32_insn *in)
{
    uint32_t a = c->r[0] & 0xFFFF, b = c->r[in->reg] & 0xFFFF;
    b32_sreg16(c, 0, b);
    b32_sreg16(c, in->reg, a);
}
static void xchg_eax_2(b32_cpu *c, const b32_insn *in)
{
    uint32_t t = c->r[0];
    c->r[0] = c->r[in->reg];
    c->r[in->reg] = t;
}

static void cbw_1(b32_cpu *c, const b32_insn *in) { (void)in; b32_sreg16(c, 0, sext(c->r[0] & 0xFF, 0)); }
static void cbw_2(b32_cpu *c, const b32_insn *in) { (void)in; c->r[0] = sext(c->r[0] & 0xFFFF, 1); }
static void cwd_1(b32_cpu *c, const b32_insn *in) { (void)in; b32_sreg16(c, 2, (c->r[0] & 0x8000) ? 0xFFFF : 0); }
static void cwd_2(b32_cpu *c, const b32_insn *in) { (void)in; c->r[2] = (c->r[0] & 0x80000000u) ? 0xFFFFFFFFu : 0; }

#define LAHF_BITS (B32_FLAG_SF | B32_FLAG_ZF | B32_FLAG_AF | B32_FLAG_PF | B32_FLAG_CF)
static void lahf(b32_cpu *c, const b32_insn *in) { (void)in; b32_sreg8(c, 4, (b32_flags_status(c) & LAHF_BITS) | 2); }
static void sahf(b32_cpu *c, const b32_insn *in)
{
    uint32_t st = b32_flags_status(c);
    (void)in;
    b32_set_status(c, (st & B32_FLAG_OF) | (b32_greg8(c, 4) & LAHF_BITS));
}
static void cmc(b32_cpu *c, const b32_insn *in) { (void)in; b32_set_status(c, b32_flags_status(c) ^ B32_FLAG_CF); }
static void clc(b32_cpu *c, const b32_insn *in) { (void)in; b32_set_status(c, b32_flags_status(c) & ~(uint32_t)B32_FLAG_CF); }
static void stc(b32_cpu *c, const b32_insn *in) { (void)in; b32_set_status(c, b32_flags_status(c) | B32_FLAG_CF); }
static void cld(b32_cpu *c, const b32_insn *in) { (void)in; c->eflags &= ~(uint32_t)B32_FLAG_DF; }
static void std_(b32_cpu *c, const b32_insn *in) { (void)in; c->eflags |= B32_FLAG_DF; }
static void salc(b32_cpu *c, const b32_insn *in) { (void)in; b32_sreg8(c, 0, b32_get_cf(c) ? 0xFF : 0); }
static void xlat(b32_cpu *c, const b32_insn *in)
{
    uint32_t a = c->r[B32_EBX] + (c->r[0] & 0xFF);
    if (in->asz16) a &= 0xFFFF;
    b32_sreg8(c, 0, b32_rd8(c, a + c->seg_base[in->seg]));
}

/* ---- BCD ----------------------------------------------------------------- */

static void daa(b32_cpu *c, const b32_insn *in)
{
    uint32_t st = b32_flags_status(c), al = c->r[0] & 0xFF, old_al = al;
    uint32_t old_cf = st & B32_FLAG_CF, cf = 0, af = 0;
    (void)in;
    if ((al & 0xF) > 9 || (st & B32_FLAG_AF)) {
        cf = old_cf || al + 6 > 0xFF;
        al = (al + 6) & 0xFF;
        af = 1;
    }
    if (old_al > 0x99 || old_cf) { al = (al + 0x60) & 0xFF; cf = 1; }
    else cf = 0;
    b32_sreg8(c, 0, al);
    b32_set_status(c, szp(al, 0) | (cf ? B32_FLAG_CF : 0) | (af ? B32_FLAG_AF : 0));
}
static void das(b32_cpu *c, const b32_insn *in)
{
    uint32_t st = b32_flags_status(c), al = c->r[0] & 0xFF, old_al = al;
    uint32_t old_cf = st & B32_FLAG_CF, cf = 0, af = 0;
    (void)in;
    if ((al & 0xF) > 9 || (st & B32_FLAG_AF)) {
        cf = old_cf || al < 6;
        al = (al - 6) & 0xFF;
        af = 1;
    }
    if (old_al > 0x99 || old_cf) { al = (al - 0x60) & 0xFF; cf = 1; }
    b32_sreg8(c, 0, al);
    b32_set_status(c, szp(al, 0) | (cf ? B32_FLAG_CF : 0) | (af ? B32_FLAG_AF : 0));
}
static void aaa(b32_cpu *c, const b32_insn *in)
{
    uint32_t st = b32_flags_status(c), ax = c->r[0] & 0xFFFF, f = 0;
    (void)in;
    if ((ax & 0xF) > 9 || (st & B32_FLAG_AF)) {
        ax = (ax + 0x106) & 0xFFFF;
        f = B32_FLAG_AF | B32_FLAG_CF;
    }
    ax &= 0xFF0F;
    b32_sreg16(c, 0, ax);
    b32_set_status(c, szp(ax & 0xFF, 0) | f);
}
static void aas(b32_cpu *c, const b32_insn *in)
{
    uint32_t st = b32_flags_status(c), ax = c->r[0] & 0xFFFF, f = 0;
    (void)in;
    if ((ax & 0xF) > 9 || (st & B32_FLAG_AF)) {
        ax = (ax - 6) & 0xFFFF;
        ax = (ax - 0x100) & 0xFFFF;
        f = B32_FLAG_AF | B32_FLAG_CF;
    }
    ax &= 0xFF0F;
    b32_sreg16(c, 0, ax);
    b32_set_status(c, szp(ax & 0xFF, 0) | f);
}
static void aam(b32_cpu *c, const b32_insn *in)
{
    uint32_t base = in->imm & 0xFF, al = c->r[0] & 0xFF;
    if (base == 0) b32_raise(c, B32_EXIT_DE);
    b32_sreg8(c, 4, al / base);
    b32_sreg8(c, 0, al % base);
    b32_set_status(c, szp(al % base, 0));
}
static void aad(b32_cpu *c, const b32_insn *in)
{
    uint32_t base = in->imm & 0xFF;
    uint32_t al = (b32_greg8(c, 0) + b32_greg8(c, 4) * base) & 0xFF;
    b32_sreg16(c, 0, al);
    b32_set_status(c, szp(al, 0));
}

/* ---- misc ---------------------------------------------------------------- */

static void nop(b32_cpu *c, const b32_insn *in) { (void)c; (void)in; }

static void cpuid(b32_cpu *c, const b32_insn *in)
{
    uint32_t leaf = c->r[0], a = 0, b = 0, cx = 0, d = 0;
    (void)in;
    if (leaf == 0) {
        a = 1;
        b = 0x756E6547; d = 0x49656E69; cx = 0x6C65746E;   /* "GenuineIntel" */
    } else if (leaf == 1) {
        a = 0x000006D6;                                     /* family 6, model 13 */
        d = c->cpuid_features;
    } else if (leaf == 0x80000000u) {
        a = 0x80000000u;
    }
    c->r[0] = a; c->r[3] = b; c->r[1] = cx; c->r[2] = d;
}

static void rdtsc(b32_cpu *c, const b32_insn *in)
{
    /* Deterministic: the retired-instruction count. */
    uint64_t t = c->stats.instructions;
    (void)in;
    c->r[0] = (uint32_t)t;
    c->r[2] = (uint32_t)(t >> 32);
}

static void int_n(b32_cpu *c, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    c->exit.vector = (uint8_t)in->imm;
    b32_set_exit(c, B32_EXIT_INT, next);
    c->eip = next;
}
static void into(b32_cpu *c, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    c->eip = next;
    if (b32_flags_status(c) & B32_FLAG_OF) {
        c->exit.vector = 4;
        b32_set_exit(c, B32_EXIT_INT, next);
    }
}
static void hlt(b32_cpu *c, const b32_insn *in) { b32_set_exit(c, B32_EXIT_HLT, in->addr); c->eip = in->addr; }
static void gp(b32_cpu *c, const b32_insn *in) { (void)in; b32_raise(c, B32_EXIT_GP); }

#define H_BOUND(SZ)                                                             \
static void bound_##SZ(b32_cpu *c, const b32_insn *in)                          \
{                                                                               \
    uint32_t ea = b32_ea(c, in), n = SZ_BYTES(SZ);                              \
    int32_t lo = (int32_t)sext(rmem(c, ea, SZ), SZ);                            \
    int32_t hi = (int32_t)sext(rmem(c, ea + n, SZ), SZ);                        \
    int32_t ix = (int32_t)sext(rreg(c, in->reg, SZ), SZ);                       \
    c->eip = in->addr + in->len;                                                \
    if (ix < lo || ix > hi) {                                                   \
        c->exit.vector = 5;                                                     \
        b32_set_exit(c, B32_EXIT_INT, in->addr);                                \
        c->eip = in->addr;                                                      \
    }                                                                           \
}
H_BOUND(1) H_BOUND(2)

/* 0F 3F <index>: call a host function. eip is set past the trap first, so
 * the callback sees where the guest will continue and may change it. */
static void hle(b32_cpu *c, const b32_insn *in)
{
    int idx = (int)in->imm, prev = c->hle_cur;
    if (idx < 0 || idx >= c->hle_count || !c->hle[idx].fn) b32_raise(c, B32_EXIT_UD);
    c->eip = in->addr + in->len;
    c->hle_cur = idx;
    c->hle[idx].fn(c, c->hle[idx].user);
    c->hle_cur = prev;
}

void b32_h_ud(b32_cpu *c, const b32_insn *in) { (void)in; b32_raise(c, B32_EXIT_UD); }
void b32_h_goto(b32_cpu *c, const b32_insn *in) { c->eip = in->imm; }

/* ---- the table ----------------------------------------------------------- */

#define SZ12(F) { NULL, F##_1, F##_2 }
#define SZ012(F) { F##_0, F##_1, F##_2 }
#define SZMEM12(F) { { NULL, NULL }, { F##_1_0, F##_1_1 }, { F##_2_0, F##_2_1 } }

const b32_ops b32_ops_tab = {
    ALU_TABLE(alu_rm_r),
    ALU_TABLE(alu_r_rm),
    ALU_TABLE(alu_rm_i),
    SZMEM_TABLE(test_rm_r),
    SZMEM_TABLE(test_rm_i),

    SZMEM_TABLE(mov_rm_r),
    SZMEM_TABLE(mov_r_rm),
    SZMEM_TABLE(mov_rm_i),
    { SZMEM_TABLE(movzx_0), SZMEM_TABLE(movzx_1) },
    { SZMEM_TABLE(movsx_0), SZMEM_TABLE(movsx_1) },
    SZ12(lea),
    SZMEM_TABLE(xchg),
    SZMEM_TABLE(xadd),
    SZMEM_TABLE(cmpxchg),
    cmpxchg8b,
    bswap,

    SZMEM_TABLE(inc_rm),
    SZMEM_TABLE(dec_rm),
    SZMEM_TABLE(grp3),
    SZMEM_TABLE(imul2),
    SZMEM_TABLE(shift),
    SZMEM12(shld),
    SZMEM12(bt_rm_r),
    SZMEM12(bt_rm_i),
    SZMEM12(bsf),
    { setcc_0, setcc_1 },
    SZMEM12(cmov),

    SZ12(push_r),
    SZ12(pop_r),
    SZ12(push_i),
    SZMEM12(push_rm),
    SZMEM12(pop_rm),
    SZ12(pusha),
    SZ12(popa),
    SZ12(pushf),
    SZ12(popf),
    SZ12(push_seg),
    SZ12(pop_seg),
    { mov_rm_seg_0, mov_rm_seg_1 },
    { mov_seg_rm_0, mov_seg_rm_1 },
    SZ12(enter),
    SZ12(leave),

    jcc,
    jmp,
    SZMEM12(jmp_rm),
    SZ12(call),
    SZMEM12(call_rm),
    SZ12(ret),
    loop_h,

    { SZ012(movs), SZ012(cmps), SZ012(stos), SZ012(lods), SZ012(scas), { NULL, NULL, NULL } },

    SZ012(moffs_ld),
    SZ012(moffs_st),
    SZ012(mov_r_i),
    SZ12(xchg_eax),
    SZ12(inc_r),
    SZ12(dec_r),

    SZ12(cbw),
    SZ12(cwd),
    lahf, sahf, cmc, clc, stc, cld, std_, salc, xlat,
    daa, das, aaa, aas, aam, aad,
    nop, cpuid, rdtsc,
    int_n, into, hlt, gp, SZ12(bound),
    hle
};
