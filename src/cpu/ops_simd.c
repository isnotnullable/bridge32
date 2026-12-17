/*
 * MMX, SSE and SSE2.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the Intel SDM (volume 1 chapters 9 to 11 and the volume 2
 * instruction pages). Floating point runs on the same rounding core as the
 * x87 (f80.c) in its IEEE single and double formats; this file adds the
 * SSE rules on top: which NaN is returned, denormals-are-zero, flush-to-
 * zero, and MXCSR exception masks (an unmasked exception stops the run with
 * B32_EXIT_SIMD before anything is written, like #XM).
 *
 * MMX registers are the significands of the x87 registers; an MMX
 * instruction makes every x87 register valid and sets TOP to 0, and emms
 * empties them again.
 */
#include "simd.h"

#include <math.h>
#include <string.h>

#define FPU (&c->fpu)

typedef union { uint8_t b[16]; uint16_t w[8]; uint32_t d[4]; uint64_t q[2]; } vec;


/* MXCSR */
enum { MX_IE = 0x01, MX_DE = 0x02, MX_ZE = 0x04, MX_OE = 0x08, MX_UE = 0x10, MX_PE = 0x20,
       MX_DAZ = 0x40, MX_FZ = 0x8000 };

/* ---- registers and operands ------------------------------------------------ */

static void mm_get(const b32_cpu *c, unsigned i, vec *v) { v->q[0] = c->fpu.st[i & 7].m; v->q[1] = 0; }

static void mm_set(b32_cpu *c, unsigned i, uint64_t q)
{
    FPU->st[i & 7].m = q;
    FPU->st[i & 7].se = 0xFFFF;
}

/* An MMX instruction: a pending x87 error is reported first (#MF). */
static void mmx_check(b32_cpu *c)
{
    if (B32_UNLIKELY(FPU->sw & 0x0080)) b32_raise(c, B32_EXIT_FPU);
}

static void mmx_enter(b32_cpu *c)
{
    FPU->top = 0;
    FPU->empty = 0;
}

static void x_get(const b32_cpu *c, unsigned i, vec *v) { memcpy(v, &c->xmm[i & 7], 16); }
static void x_set(b32_cpu *c, unsigned i, const vec *v) { memcpy(&c->xmm[i & 7], v, 16); }

/* Reads n (4, 8 or 16) bytes of memory operand. */
static void mem_get(b32_cpu *c, const b32_insn *in, vec *v, unsigned n)
{
    uint32_t a = b32_ea(c, in);
    if (n == 16 && (in->imm2 & V_AL) && (a & 15)) b32_raise(c, B32_EXIT_GP);
    memset(v, 0, sizeof *v);
    if (n == 16) {
        b32_probe_read(c, a, 16);
        v->q[0] = b32_rd64(c, a);
        v->q[1] = b32_rd64(c, a + 8);
    } else if (n == 8) {
        v->q[0] = b32_rd64(c, a);
    } else if (n == 4) {
        v->d[0] = b32_rd32(c, a);
    } else {
        v->w[0] = (uint16_t)b32_rd16(c, a);
    }
}

static void mem_put(b32_cpu *c, const b32_insn *in, const vec *v, unsigned n, int align)
{
    uint32_t a = b32_ea(c, in);
    if (align && (a & 15)) b32_raise(c, B32_EXIT_GP);
    if (n == 16) {
        b32_probe_write(c, a, 16);
        b32_wr64(c, a, v->q[0]);
        b32_wr64(c, a + 8, v->q[1]);
    } else if (n == 8) {
        b32_wr64(c, a, v->q[0]);
    } else {
        b32_wr32(c, a, v->d[0]);
    }
}

/* The r/m source: n bytes from memory, or the whole register. */
static void src_get(b32_cpu *c, const b32_insn *in, vec *v, unsigned n)
{
    if (in->mem) mem_get(c, in, v, n);
    else if ((in->imm2 & V_X) && !(in->imm2 & V_SRCMM)) x_get(c, in->rm, v);
    else mm_get(c, in->rm, v);
}

/* ---- packed integer -------------------------------------------------------- */


static int8_t sat8(int v) { return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v); }
static uint8_t usat8(int v) { return (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v); }
static int16_t sat16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static uint16_t usat16(int32_t v) { return (uint16_t)(v > 65535 ? 65535 : v < 0 ? 0 : v); }

/* Shifts each element of d by count (>= the width clears it, or fills it
 * with the sign for arithmetic shifts). */
static void shift(unsigned op, vec *d, uint64_t count, unsigned n)
{
    unsigned i;
    switch (op) {
    case P_SRLW: case P_SLLW: case P_SRAW:
        for (i = 0; i < n / 2; i++) {
            uint16_t x = d->w[i];
            if (op == P_SRAW) d->w[i] = (uint16_t)((int16_t)x >> (count > 15 ? 15 : count));
            else if (count > 15) d->w[i] = 0;
            else d->w[i] = (uint16_t)(op == P_SRLW ? x >> count : x << count);
        }
        break;
    case P_SRLD: case P_SLLD: case P_SRAD:
        for (i = 0; i < n / 4; i++) {
            uint32_t x = d->d[i];
            if (op == P_SRAD) d->d[i] = (uint32_t)((int32_t)x >> (count > 31 ? 31 : count));
            else if (count > 31) d->d[i] = 0;
            else d->d[i] = op == P_SRLD ? x >> count : x << count;
        }
        break;
    case P_SRLQ: case P_SLLQ:
        for (i = 0; i < n / 8; i++) {
            if (count > 63) d->q[i] = 0;
            else d->q[i] = op == P_SRLQ ? d->q[i] >> count : d->q[i] << count;
        }
        break;
    default: {                                  /* byte shifts of the whole register */
        vec r;
        unsigned k = count > 16 ? 16 : (unsigned)count;
        memset(&r, 0, sizeof r);
        for (i = 0; i < 16; i++) {
            if (op == P_SRLDQ) { if (i + k < 16) r.b[i] = d->b[i + k]; }
            else if (i >= k) r.b[i] = d->b[i - k];
        }
        *d = r;
        break;
    }
    }
}

static void pint(unsigned op, vec *d, const vec *s, unsigned n)
{
    vec r = *d;
    unsigned i, h = n / 2;
    switch (op) {
    case P_ADDB: for (i = 0; i < n; i++) r.b[i] = (uint8_t)(d->b[i] + s->b[i]); break;
    case P_ADDW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)(d->w[i] + s->w[i]); break;
    case P_ADDD: for (i = 0; i < n / 4; i++) r.d[i] = d->d[i] + s->d[i]; break;
    case P_ADDQ: for (i = 0; i < n / 8; i++) r.q[i] = d->q[i] + s->q[i]; break;
    case P_SUBB: for (i = 0; i < n; i++) r.b[i] = (uint8_t)(d->b[i] - s->b[i]); break;
    case P_SUBW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)(d->w[i] - s->w[i]); break;
    case P_SUBD: for (i = 0; i < n / 4; i++) r.d[i] = d->d[i] - s->d[i]; break;
    case P_SUBQ: for (i = 0; i < n / 8; i++) r.q[i] = d->q[i] - s->q[i]; break;
    case P_ADDSB: for (i = 0; i < n; i++) r.b[i] = (uint8_t)sat8((int8_t)d->b[i] + (int8_t)s->b[i]); break;
    case P_ADDSW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)sat16((int16_t)d->w[i] + (int16_t)s->w[i]); break;
    case P_ADDUSB: for (i = 0; i < n; i++) r.b[i] = usat8(d->b[i] + s->b[i]); break;
    case P_ADDUSW: for (i = 0; i < n / 2; i++) r.w[i] = usat16((int32_t)d->w[i] + s->w[i]); break;
    case P_SUBSB: for (i = 0; i < n; i++) r.b[i] = (uint8_t)sat8((int8_t)d->b[i] - (int8_t)s->b[i]); break;
    case P_SUBSW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)sat16((int16_t)d->w[i] - (int16_t)s->w[i]); break;
    case P_SUBUSB: for (i = 0; i < n; i++) r.b[i] = usat8(d->b[i] - s->b[i]); break;
    case P_SUBUSW: for (i = 0; i < n / 2; i++) r.w[i] = usat16((int32_t)d->w[i] - s->w[i]); break;
    case P_MULLW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)((int32_t)(int16_t)d->w[i] * (int16_t)s->w[i]); break;
    case P_MULHW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)((uint32_t)((int32_t)(int16_t)d->w[i] * (int16_t)s->w[i]) >> 16); break;
    case P_MULHUW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)(((uint32_t)d->w[i] * s->w[i]) >> 16); break;
    case P_MULUDQ: for (i = 0; i < n / 8; i++) r.q[i] = (uint64_t)d->d[2 * i] * s->d[2 * i]; break;
    case P_MADDWD:
        for (i = 0; i < n / 4; i++)
            r.d[i] = (uint32_t)((int32_t)(int16_t)d->w[2 * i] * (int16_t)s->w[2 * i]) +
                     (uint32_t)((int32_t)(int16_t)d->w[2 * i + 1] * (int16_t)s->w[2 * i + 1]);
        break;
    case P_SADBW:
        for (i = 0; i < n / 8; i++) {
            unsigned k, sum = 0;
            for (k = 0; k < 8; k++) {
                int x = d->b[8 * i + k] - s->b[8 * i + k];
                sum += (unsigned)(x < 0 ? -x : x);
            }
            r.q[i] = sum;
        }
        break;
    case P_AVGB: for (i = 0; i < n; i++) r.b[i] = (uint8_t)((d->b[i] + s->b[i] + 1) >> 1); break;
    case P_AVGW: for (i = 0; i < n / 2; i++) r.w[i] = (uint16_t)(((uint32_t)d->w[i] + s->w[i] + 1) >> 1); break;
    case P_MINUB: for (i = 0; i < n; i++) r.b[i] = d->b[i] < s->b[i] ? d->b[i] : s->b[i]; break;
    case P_MAXUB: for (i = 0; i < n; i++) r.b[i] = d->b[i] > s->b[i] ? d->b[i] : s->b[i]; break;
    case P_MINSW: for (i = 0; i < n / 2; i++) r.w[i] = (int16_t)d->w[i] < (int16_t)s->w[i] ? d->w[i] : s->w[i]; break;
    case P_MAXSW: for (i = 0; i < n / 2; i++) r.w[i] = (int16_t)d->w[i] > (int16_t)s->w[i] ? d->w[i] : s->w[i]; break;
    case P_CMPEQB: for (i = 0; i < n; i++) r.b[i] = d->b[i] == s->b[i] ? 0xFF : 0; break;
    case P_CMPEQW: for (i = 0; i < n / 2; i++) r.w[i] = d->w[i] == s->w[i] ? 0xFFFF : 0; break;
    case P_CMPEQD: for (i = 0; i < n / 4; i++) r.d[i] = d->d[i] == s->d[i] ? 0xFFFFFFFFu : 0; break;
    case P_CMPGTB: for (i = 0; i < n; i++) r.b[i] = (int8_t)d->b[i] > (int8_t)s->b[i] ? 0xFF : 0; break;
    case P_CMPGTW: for (i = 0; i < n / 2; i++) r.w[i] = (int16_t)d->w[i] > (int16_t)s->w[i] ? 0xFFFF : 0; break;
    case P_CMPGTD: for (i = 0; i < n / 4; i++) r.d[i] = (int32_t)d->d[i] > (int32_t)s->d[i] ? 0xFFFFFFFFu : 0; break;
    case P_AND: r.q[0] = d->q[0] & s->q[0]; r.q[1] = d->q[1] & s->q[1]; break;
    case P_ANDN: r.q[0] = ~d->q[0] & s->q[0]; r.q[1] = ~d->q[1] & s->q[1]; break;
    case P_OR: r.q[0] = d->q[0] | s->q[0]; r.q[1] = d->q[1] | s->q[1]; break;
    case P_XOR: r.q[0] = d->q[0] ^ s->q[0]; r.q[1] = d->q[1] ^ s->q[1]; break;
    case P_PACKSSWB:
        for (i = 0; i < h; i++) {
            r.b[i] = (uint8_t)sat8((int16_t)d->w[i]);
            r.b[h + i] = (uint8_t)sat8((int16_t)s->w[i]);
        }
        break;
    case P_PACKUSWB:
        for (i = 0; i < h; i++) {
            r.b[i] = usat8((int16_t)d->w[i]);
            r.b[h + i] = usat8((int16_t)s->w[i]);
        }
        break;
    case P_PACKSSDW:
        for (i = 0; i < h / 2; i++) {
            r.w[i] = (uint16_t)sat16((int32_t)d->d[i]);
            r.w[h / 2 + i] = (uint16_t)sat16((int32_t)s->d[i]);
        }
        break;
    case P_UNPLBW: for (i = 0; i < h; i++) { r.b[2 * i] = d->b[i]; r.b[2 * i + 1] = s->b[i]; } break;
    case P_UNPHBW: for (i = 0; i < h; i++) { r.b[2 * i] = d->b[h + i]; r.b[2 * i + 1] = s->b[h + i]; } break;
    case P_UNPLWD: for (i = 0; i < h / 2; i++) { r.w[2 * i] = d->w[i]; r.w[2 * i + 1] = s->w[i]; } break;
    case P_UNPHWD: for (i = 0; i < h / 2; i++) { r.w[2 * i] = d->w[h / 2 + i]; r.w[2 * i + 1] = s->w[h / 2 + i]; } break;
    case P_UNPLDQ: for (i = 0; i < h / 4; i++) { r.d[2 * i] = d->d[i]; r.d[2 * i + 1] = s->d[i]; } break;
    case P_UNPHDQ: for (i = 0; i < h / 4; i++) { r.d[2 * i] = d->d[h / 4 + i]; r.d[2 * i + 1] = s->d[h / 4 + i]; } break;
    case P_UNPLQDQ: r.q[0] = d->q[0]; r.q[1] = s->q[0]; break;
    case P_UNPHQDQ: r.q[0] = d->q[1]; r.q[1] = s->q[1]; break;
    default:                                        /* shifts by a register count */
        shift(op, &r, s->q[0], n);
        break;
    }
    if (n == 8) r.q[1] = 0;
    *d = r;
}

static void h_pint(b32_cpu *c, const b32_insn *in)
{
    unsigned n = (in->imm2 & V_X) ? 16 : 8;
    vec d, s;
    if (n == 8) mmx_check(c);
    src_get(c, in, &s, n);
    if (n == 16) {
        x_get(c, in->reg, &d);
        pint(in->op, &d, &s, n);
        x_set(c, in->reg, &d);
    } else {
        mmx_enter(c);
        mm_get(c, in->reg, &d);
        pint(in->op, &d, &s, n);
        mm_set(c, in->reg, d.q[0]);
    }
}

/* psrlw/psraw/psllw ... by imm8 (in->imm); the register is in->rm */
static void h_pshift_imm(b32_cpu *c, const b32_insn *in)
{
    vec d;
    if (in->imm2 & V_X) {
        x_get(c, in->rm, &d);
        shift(in->op, &d, in->imm & 0xFF, 16);
        x_set(c, in->rm, &d);
    } else {
        mmx_check(c);
        mmx_enter(c);
        mm_get(c, in->rm, &d);
        shift(in->op, &d, in->imm & 0xFF, 8);
        mm_set(c, in->rm, d.q[0]);
    }
}

/* ---- moves ------------------------------------------------------------------- */


static void h_mov(b32_cpu *c, const b32_insn *in)
{
    vec v, d;
    int al = (in->imm2 & V_AL) != 0;
    switch (in->op) {
    case M_LOAD16:
        src_get(c, in, &v, 16);
        x_set(c, in->reg, &v);
        return;
    case M_STORE16:
        x_get(c, in->reg, &v);
        if (in->mem) mem_put(c, in, &v, 16, al);
        else x_set(c, in->rm, &v);
        return;
    case M_MOVSS: case M_MOVSD: {
        unsigned n = in->op == M_MOVSS ? 4 : 8;
        if (in->mem) { mem_get(c, in, &v, n); x_set(c, in->reg, &v); return; }
        x_get(c, in->rm, &v);
        x_get(c, in->reg, &d);
        if (n == 4) d.d[0] = v.d[0]; else d.q[0] = v.q[0];
        x_set(c, in->reg, &d);
        return;
    }
    case M_MOVSS_ST: case M_MOVSD_ST: {
        unsigned n = in->op == M_MOVSS_ST ? 4 : 8;
        x_get(c, in->reg, &v);
        if (in->mem) { mem_put(c, in, &v, n, 0); return; }
        x_get(c, in->rm, &d);
        if (n == 4) d.d[0] = v.d[0]; else d.q[0] = v.q[0];
        x_set(c, in->rm, &d);
        return;
    }
    case M_MOVLP: case M_MOVHP:
        if (in->mem) mem_get(c, in, &v, 8);
        else {                                   /* movhlps / movlhps */
            x_get(c, in->rm, &v);
            if (in->op == M_MOVLP) v.q[0] = v.q[1];
        }
        x_get(c, in->reg, &d);
        d.q[in->op == M_MOVHP] = v.q[0];
        x_set(c, in->reg, &d);
        return;
    case M_MOVLP_ST: case M_MOVHP_ST:
        x_get(c, in->reg, &v);
        v.q[0] = v.q[in->op == M_MOVHP_ST];
        mem_put(c, in, &v, 8, 0);
        return;
    case M_MOVQ_X:
        src_get(c, in, &v, 8);
        v.q[1] = 0;
        x_set(c, in->reg, &v);
        return;
    case M_MOVQ_X_ST:
        x_get(c, in->reg, &v);
        v.q[1] = 0;
        if (in->mem) mem_put(c, in, &v, 8, 0);
        else x_set(c, in->rm, &v);
        return;
    case M_MOVD_LOAD:
        memset(&v, 0, sizeof v);
        v.d[0] = in->mem ? b32_rd32(c, b32_ea(c, in)) : c->r[in->rm];
        if (in->imm2 & V_X) { x_set(c, in->reg, &v); return; }
        mmx_check(c);
        mmx_enter(c);
        mm_set(c, in->reg, v.q[0]);
        return;
    case M_MOVD_STORE:
        if (in->imm2 & V_X) x_get(c, in->reg, &v);
        else { mmx_check(c); mm_get(c, in->reg, &v); }
        if (in->mem) b32_wr32(c, b32_ea(c, in), v.d[0]);
        else c->r[in->rm] = v.d[0];
        if (!(in->imm2 & V_X)) mmx_enter(c);
        return;
    case M_MOVQ_MM:
        mmx_check(c);
        src_get(c, in, &v, 8);
        mmx_enter(c);
        mm_set(c, in->reg, v.q[0]);
        return;
    case M_MOVQ_MM_ST:
        mmx_check(c);
        mm_get(c, in->reg, &v);
        if (in->mem) mem_put(c, in, &v, 8, 0);
        mmx_enter(c);
        if (!in->mem) mm_set(c, in->rm, v.q[0]);
        return;
    case M_MOVQ2DQ:
        mmx_check(c);
        mm_get(c, in->rm, &v);
        mmx_enter(c);
        x_set(c, in->reg, &v);
        return;
    case M_MOVDQ2Q:
        mmx_check(c);
        x_get(c, in->rm, &v);
        mmx_enter(c);
        mm_set(c, in->reg, v.q[0]);
        return;
    default:                                     /* movnti m32, r32 */
        b32_wr32(c, b32_ea(c, in), c->r[in->reg]);
        return;
    }
}

/* maskmovq / maskmovdqu: the bytes whose mask byte has its top bit set go
 * to [edi] (DS, or the override). */
static void h_maskmov(b32_cpu *c, const b32_insn *in)
{
    vec v, m;
    unsigned i, n = (in->imm2 & V_X) ? 16 : 8;
    uint32_t a = c->r[B32_EDI] + c->seg_base[in->seg];
    if (n == 16) { x_get(c, in->reg, &v); x_get(c, in->rm, &m); }
    else { mmx_check(c); mm_get(c, in->reg, &v); mm_get(c, in->rm, &m); }
    for (i = 0; i < n; i++)
        if (m.b[i] & 0x80) b32_probe_write(c, a + i, 1);
    for (i = 0; i < n; i++)
        if (m.b[i] & 0x80) b32_wr8(c, a + i, v.b[i]);
    if (n == 8) mmx_enter(c);
}

/* pmovmskb, movmskps, movmskpd: r32 <- sign bits. in->op: element bytes */
static void h_movmsk(b32_cpu *c, const b32_insn *in)
{
    vec v;
    unsigned i, sz = in->op, n = (in->imm2 & V_X) ? 16 : 8, r = 0;
    if (n == 8) { mmx_check(c); mm_get(c, in->rm, &v); mmx_enter(c); }
    else x_get(c, in->rm, &v);
    for (i = 0; i < n / sz; i++) r |= (unsigned)(v.b[i * sz + sz - 1] >> 7) << i;
    c->r[in->reg] = r;
}

/* pextrw r32, mm/xmm, imm8 and pinsrw mm/xmm, r32/m16, imm8 (in->op 1) */
static void h_pextrw(b32_cpu *c, const b32_insn *in)
{
    vec v;
    unsigned n = (in->imm2 & V_X) ? 16 : 8, k = (in->imm & 0xFF) % (n / 2);
    if (in->op) {
        uint16_t w = in->mem ? (uint16_t)b32_rd16(c, b32_ea(c, in)) : (uint16_t)c->r[in->rm];
        if (n == 16) { x_get(c, in->reg, &v); v.w[k] = w; x_set(c, in->reg, &v); return; }
        mmx_check(c);
        mmx_enter(c);
        mm_get(c, in->reg, &v);
        v.w[k] = w;
        mm_set(c, in->reg, v.q[0]);
        return;
    }
    if (n == 8) { mmx_check(c); mm_get(c, in->rm, &v); mmx_enter(c); }
    else x_get(c, in->rm, &v);
    c->r[in->reg] = v.w[k];
}

/* pshufw / pshufd / pshufhw / pshuflw (in->op 0..3), shufps / shufpd (4, 5) */
static void h_shuf(b32_cpu *c, const b32_insn *in)
{
    vec s, d, r;
    unsigned i, im = in->imm & 0xFF;
    if (in->op == 0) {
        mmx_check(c);
        src_get(c, in, &s, 8);
        mmx_enter(c);
        for (i = 0; i < 4; i++) r.w[i] = s.w[(im >> (2 * i)) & 3];
        mm_set(c, in->reg, r.q[0]);
        return;
    }
    src_get(c, in, &s, 16);
    x_get(c, in->reg, &d);
    r = s;
    switch (in->op) {
    case 1: for (i = 0; i < 4; i++) r.d[i] = s.d[(im >> (2 * i)) & 3]; break;
    case 2: for (i = 0; i < 4; i++) r.w[4 + i] = s.w[4 + ((im >> (2 * i)) & 3)]; break;
    case 3: for (i = 0; i < 4; i++) r.w[i] = s.w[(im >> (2 * i)) & 3]; break;
    case 4:
        r.d[0] = d.d[im & 3]; r.d[1] = d.d[(im >> 2) & 3];
        r.d[2] = s.d[(im >> 4) & 3]; r.d[3] = s.d[(im >> 6) & 3];
        break;
    default:
        r.q[0] = d.q[im & 1]; r.q[1] = s.q[(im >> 1) & 1];
        break;
    }
    x_set(c, in->reg, &r);
}

static void h_emms(b32_cpu *c, const b32_insn *in)
{
    (void)in;
    mmx_check(c);
    FPU->empty = 0xFF;
    FPU->top = 0;
}

/* ---- SSE floating point ------------------------------------------------------- */

typedef struct { unsigned rc, daz, ftz, masks, exc; } sse_env;

static void sse_begin(const b32_cpu *c, sse_env *s)
{
    s->rc = (c->mxcsr >> 13) & 3;
    s->daz = (c->mxcsr & MX_DAZ) != 0;
    s->ftz = (c->mxcsr & MX_FZ) != 0;
    s->masks = (c->mxcsr >> 7) & 0x3F;
    s->exc = 0;
}

/* Folds the raised exceptions into MXCSR. An unmasked one stops the
 * instruction before it writes anything (#XM). */
static void sse_end(b32_cpu *c, const sse_env *s)
{
    unsigned pre = s->exc & (MX_IE | MX_DE | MX_ZE);
    if (pre & ~s->masks) {
        c->mxcsr |= pre;
        b32_raise(c, B32_EXIT_SIMD);
    }
    c->mxcsr |= s->exc & 0x3F;
    if (s->exc & ~s->masks & 0x3F) b32_raise(c, B32_EXIT_SIMD);
}

static int is_nan(int dbl, uint64_t x)
{
    return dbl ? (x & 0x7FFFFFFFFFFFFFFFull) > 0x7FF0000000000000ull : (x & 0x7FFFFFFFu) > 0x7F800000u;
}

static int is_snan(int dbl, uint64_t x)
{
    return is_nan(dbl, x) && !(dbl ? (x >> 51) & 1 : (x >> 22) & 1);
}

static uint64_t quiet(int dbl, uint64_t x) { return x | (dbl ? 1ull << 51 : 1ull << 22); }

static int is_denormal(int dbl, uint64_t x)
{
    return dbl ? (x & 0x7FF0000000000000ull) == 0 && (x & 0xFFFFFFFFFFFFFull) != 0
               : (x & 0x7F800000u) == 0 && (x & 0x7FFFFFu) != 0;
}

static uint64_t sign_bit(int dbl) { return dbl ? 1ull << 63 : 1ull << 31; }

/* A denormal source: zero under DAZ, else the DE flag. */
static uint64_t operand(sse_env *s, int dbl, uint64_t x)
{
    if (!is_denormal(dbl, x)) return x;
    if (s->daz) return x & sign_bit(dbl);
    s->exc |= MX_DE;
    return x;
}

static b32_f80 to80(int dbl, uint64_t x)
{
    f80_env e = { 0, 64, 0, 0 };
    return dbl ? f80_from_f64(&e, x) : f80_from_f32(&e, (uint32_t)x);
}

static void env_for(const sse_env *s, int dbl, f80_env *e)
{
    e->rc = s->rc;
    e->pc = 64;
    e->exc = 0;
    e->fmt = dbl ? F80_FMT_DBL : F80_FMT_SGL;
}

/* Unmasked underflow or overflow: a tiny result is enough for UE, and PE
 * says whether the result was exact before it was denormalised or
 * overflowed (the handler gets it with the exponent wrapped). */
static unsigned unmasked_ou(const sse_env *s, unsigned exc)
{
    if ((exc & F80_TINY) && !(s->masks & MX_UE))
        return (exc & ~(unsigned)MX_PE) | MX_UE | ((exc & F80_WIDE_PE) ? MX_PE : 0);
    if ((exc & F80_OE) && !(s->masks & MX_OE))
        return (exc & ~(unsigned)MX_PE) | ((exc & F80_WIDE_PE) ? MX_PE : 0);
    return exc;
}

/* Packs a result of the IEEE-format core, applying flush-to-zero. */
static uint64_t from80(sse_env *s, int dbl, f80_env *e, b32_f80 r)
{
    f80_env x = { 0, 64, 0, 0 };
    unsigned exc = unmasked_ou(s, e->exc);
    if (exc & F80_TINY && !(s->masks & MX_UE)) exc |= MX_UE;
    else if ((exc & F80_TINY) && s->ftz) {
        s->exc |= MX_UE | MX_PE | (exc & 0x3F & ~(unsigned)(MX_UE | MX_PE));
        return F80_SIGN(r) ? sign_bit(dbl) : 0;
    }
    s->exc |= exc & 0x3F;
    /* the core returns a denormal result with the format's minimum
     * exponent and the integer bit clear */
    if (F80_EXP(r) != 0 && F80_EXP(r) != 0x7FFF && !(r.m >> 63))
        return (F80_SIGN(r) ? sign_bit(dbl) : 0) | (r.m >> (dbl ? 11 : 40));
    return dbl ? f80_to_f64(&x, r) : f80_to_f32(&x, r);
}

/* The NaN result of a two-operand instruction: the first NaN source, quiet. */
static int nan2(sse_env *s, int dbl, uint64_t a, uint64_t b, uint64_t *r)
{
    if (!is_nan(dbl, a) && !is_nan(dbl, b)) return 0;
    if (is_snan(dbl, a) || is_snan(dbl, b)) s->exc |= MX_IE;
    *r = quiet(dbl, is_nan(dbl, a) ? a : b);
    return 1;
}


static uint64_t farith(b32_cpu *c, sse_env *s, int op, int dbl, uint64_t a, uint64_t b)
{
    f80_env e;
    b32_f80 r;
    uint64_t n;
    if (op == F_RCP || op == F_RSQRT) return b32_approx(c->fp_model, op == F_RSQRT, (uint32_t)b);
    if (op == F_SQRT) {
        if (is_nan(dbl, b)) { if (is_snan(dbl, b)) s->exc |= MX_IE; return quiet(dbl, b); }
        b = operand(s, dbl, b);
        env_for(s, dbl, &e);
        r = f80_sqrt(&e, to80(dbl, b));
        return from80(s, dbl, &e, r);
    }
    if (op == F_MIN || op == F_MAX) {
        f80_env x = { 0, 64, 0, 0 };
        int rel;
        if (is_nan(dbl, a) || is_nan(dbl, b)) {
            s->exc |= MX_IE;
            return s->daz && is_denormal(dbl, b) ? b & sign_bit(dbl) : b;
        }
        a = operand(s, dbl, a);
        b = operand(s, dbl, b);
        rel = f80_compare(&x, to80(dbl, a), to80(dbl, b), 1);
        if (op == F_MIN) return rel < 0 ? a : b;
        return rel == 1 ? a : b;
    }
    if (nan2(s, dbl, a, b, &n)) return n;
    a = operand(s, dbl, a);
    b = operand(s, dbl, b);
    env_for(s, dbl, &e);
    switch (op) {
    case F_ADD: r = f80_add(&e, to80(dbl, a), to80(dbl, b)); break;
    case F_SUB: r = f80_sub(&e, to80(dbl, a), to80(dbl, b)); break;
    case F_MUL: r = f80_mul(&e, to80(dbl, a), to80(dbl, b)); break;
    default:    r = f80_div(&e, to80(dbl, a), to80(dbl, b)); break;
    }
    return from80(s, dbl, &e, r);
}

static uint64_t lane(const vec *v, int dbl, unsigned i) { return dbl ? v->q[i] : v->d[i]; }
static void set_lane(vec *v, int dbl, unsigned i, uint64_t x)
{
    if (dbl) v->q[i] = x; else v->d[i] = (uint32_t)x;
}

static unsigned lanes(const b32_insn *in) { return (in->imm2 & V_SCAL) ? 1 : (in->imm2 & V_DBL) ? 2 : 4; }
static unsigned src_bytes(const b32_insn *in)
{
    return (in->imm2 & V_SCAL) ? ((in->imm2 & V_DBL) ? 8 : 4) : 16;
}

#if B32_HOST_SSE
#include <emmintrin.h>

/*
 * The host's SSE unit runs the same instruction on the same bits, so
 * results, NaNs, DAZ, FTZ and the exception flags are those of the real
 * CPU. Only used while the guest masks every exception, as code nearly
 * always does: an unmasked underflow is detected differently (even when
 * exact), and an unmasked exception must not reach the host. The host's
 * sticky flags may keep flags the guest raised.
 */
static void host_farith(b32_cpu *c, const b32_insn *in, const vec *dv, const vec *vv, vec *rv)
{
    unsigned host = _mm_getcsr(), want = c->mxcsr & 0xFFFFu, scal = (in->imm2 & V_SCAL) != 0, restore = 0;
    /* The host's control bits must be the guest's, and the host's sticky
     * flags a subset of the guest's, so the flags after the operation are
     * exactly what to merge. Usually both already hold (default control
     * word, and PE set on both sides), which avoids reloading MXCSR. */
    if ((host & 0xFFC0u) != (want & 0xFFC0u)) {
        _mm_setcsr(want);
        restore = 1;
    } else if (host & ~want & 0x3Fu) {
        _mm_setcsr(want);
    }
    if (in->imm2 & V_DBL) {
        __m128d d = _mm_loadu_pd((const double *)dv->q), v = _mm_loadu_pd((const double *)vv->q), r;
        switch (in->op) {
        case F_ADD: r = scal ? _mm_add_sd(d, v) : _mm_add_pd(d, v); break;
        case F_SUB: r = scal ? _mm_sub_sd(d, v) : _mm_sub_pd(d, v); break;
        case F_MUL: r = scal ? _mm_mul_sd(d, v) : _mm_mul_pd(d, v); break;
        case F_DIV: r = scal ? _mm_div_sd(d, v) : _mm_div_pd(d, v); break;
        case F_MIN: r = scal ? _mm_min_sd(d, v) : _mm_min_pd(d, v); break;
        case F_MAX: r = scal ? _mm_max_sd(d, v) : _mm_max_pd(d, v); break;
        default:    r = scal ? _mm_sqrt_sd(d, v) : _mm_sqrt_pd(v); break;
        }
        _mm_storeu_pd((double *)rv->q, r);
    } else {
        __m128 d = _mm_loadu_ps((const float *)dv->d), v = _mm_loadu_ps((const float *)vv->d), r;
        switch (in->op) {
        case F_ADD: r = scal ? _mm_add_ss(d, v) : _mm_add_ps(d, v); break;
        case F_SUB: r = scal ? _mm_sub_ss(d, v) : _mm_sub_ps(d, v); break;
        case F_MUL: r = scal ? _mm_mul_ss(d, v) : _mm_mul_ps(d, v); break;
        case F_DIV: r = scal ? _mm_div_ss(d, v) : _mm_div_ps(d, v); break;
        case F_MIN: r = scal ? _mm_min_ss(d, v) : _mm_min_ps(d, v); break;
        case F_MAX: r = scal ? _mm_max_ss(d, v) : _mm_max_ps(d, v); break;
        default:    r = scal ? _mm_move_ss(d, _mm_sqrt_ss(v)) : _mm_sqrt_ps(v); break;
        }
        _mm_storeu_ps((float *)rv->d, r);
    }
    c->mxcsr |= _mm_getcsr() & 0x3Fu;
    if (restore) _mm_setcsr(host);
}
#endif

/* add sub mul div min max sqrt rcp rsqrt, ps pd ss sd */
static void h_farith(b32_cpu *c, const b32_insn *in)
{
    sse_env s;
    vec d, v, r;
    int dbl = (in->imm2 & V_DBL) != 0;
    unsigned i, n = lanes(in);
    src_get(c, in, &v, src_bytes(in));
    x_get(c, in->reg, &d);
#if B32_HOST_SSE
    if (!c->soft_fp && in->op <= F_SQRT && (c->mxcsr & 0x1F80u) == 0x1F80u) {
        host_farith(c, in, &d, &v, &r);
        x_set(c, in->reg, &r);
        return;
    }
#endif
    sse_begin(c, &s);
    r = d;
    for (i = 0; i < n; i++) {
        sse_env l = s;
        l.exc = 0;
        set_lane(&r, dbl, i, farith(c, &l, in->op, dbl, lane(&d, dbl, i), lane(&v, dbl, i)));
        if (l.exc & (MX_IE | MX_ZE)) l.exc &= ~(unsigned)MX_DE;   /* as on the x87 */
        s.exc |= l.exc;
    }
    sse_end(c, &s);
    x_set(c, in->reg, &r);
}

/* cmpps / cmppd / cmpss / cmpsd with predicate in->imm (0..7) */
static int fcompare(sse_env *s, int dbl, uint64_t a, uint64_t b, unsigned pred)
{
    f80_env x = { 0, 64, 0, 0 };
    int unord = is_nan(dbl, a) || is_nan(dbl, b), rel = 2, res;
    if (is_snan(dbl, a) || is_snan(dbl, b)) s->exc |= MX_IE;
    else if (unord && ((pred & 3) == 1 || (pred & 3) == 2)) s->exc |= MX_IE;   /* lt le nlt nle */
    if (!unord) {
        a = operand(s, dbl, a);
        b = operand(s, dbl, b);
        rel = f80_compare(&x, to80(dbl, a), to80(dbl, b), 1);
    }
    switch (pred & 3) {
    case 0: res = rel == 0; break;
    case 1: res = rel < 0; break;
    case 2: res = rel <= 0; break;
    default: res = unord; break;
    }
    return (pred & 4) ? !res : res;
}

static void h_fcmp(b32_cpu *c, const b32_insn *in)
{
    sse_env s;
    vec d, v, r;
    int dbl = (in->imm2 & V_DBL) != 0;
    unsigned i, n = lanes(in);
    src_get(c, in, &v, src_bytes(in));
    x_get(c, in->reg, &d);
    sse_begin(c, &s);
    r = d;
    for (i = 0; i < n; i++)
        set_lane(&r, dbl, i, fcompare(&s, dbl, lane(&d, dbl, i), lane(&v, dbl, i), in->imm & 7) ? ~0ull : 0);
    sse_end(c, &s);
    x_set(c, in->reg, &r);
}

/* comiss comisd ucomiss ucomisd (in->op 1: unordered compare) */
static void h_comis(b32_cpu *c, const b32_insn *in)
{
    sse_env s;
    vec d, v;
    f80_env x = { 0, 64, 0, 0 };
    int dbl = (in->imm2 & V_DBL) != 0, rel = 2;
    uint64_t a, b;
    src_get(c, in, &v, dbl ? 8 : 4);
    x_get(c, in->reg, &d);
    sse_begin(c, &s);
    a = lane(&d, dbl, 0);
    b = lane(&v, dbl, 0);
    if (is_nan(dbl, a) || is_nan(dbl, b)) {
        if (!in->op || is_snan(dbl, a) || is_snan(dbl, b)) s.exc |= MX_IE;
    } else {
        a = operand(&s, dbl, a);
        b = operand(&s, dbl, b);
        rel = f80_compare(&x, to80(dbl, a), to80(dbl, b), 1);
    }
    sse_end(c, &s);
    b32_set_status(c, rel < 0 ? B32_FLAG_CF : rel == 0 ? B32_FLAG_ZF : rel == 1 ? 0
                   : (B32_FLAG_ZF | B32_FLAG_PF | B32_FLAG_CF));
}

/* ---- conversions -------------------------------------------------------------- */


/* float lane -> int32, as cvt(t)ss2si: out of range or NaN gives 0x80000000 and IE */
static uint32_t f2i(sse_env *s, int dbl, uint64_t x, int trunc)
{
    f80_env e = { 0, 64, 0, 0 };
    int64_t v;
    if (is_nan(dbl, x)) { s->exc |= MX_IE; return 0x80000000u; }
    if (is_denormal(dbl, x) && s->daz) x &= sign_bit(dbl);
    e.rc = s->rc;
    v = f80_to_int(&e, to80(dbl, x), 32, trunc);
    s->exc |= e.exc & (MX_IE | MX_PE);
    return (uint32_t)v;
}

/* int32 -> float lane */
static uint64_t i2f(sse_env *s, int dbl, int32_t v)
{
    f80_env e = { 0, 64, 0, 0 };
    uint64_t r;
    e.rc = s->rc;
    r = dbl ? f80_to_f64(&e, f80_from_i64(v)) : f80_to_f32(&e, f80_from_i64(v));
    s->exc |= e.exc & MX_PE;
    return r;
}

/* float lane -> the other format */
static uint64_t f2f(sse_env *s, int to_dbl, uint64_t x)
{
    int from_dbl = !to_dbl;
    f80_env e;
    if (is_nan(from_dbl, x)) {
        f80_env q = { 0, 64, 0, 0 };
        if (is_snan(from_dbl, x)) s->exc |= MX_IE;
        x = quiet(from_dbl, x);
        return to_dbl ? f80_to_f64(&q, to80(0, x)) : f80_to_f32(&q, to80(1, x));
    }
    x = operand(s, from_dbl, x);
    env_for(s, to_dbl, &e);
    {
        b32_f80 v = to80(from_dbl, x);
        f80_env r = e;
        /* round to the narrower format through the IEEE-format core */
        uint64_t out = to_dbl ? f80_to_f64(&r, v) : f80_to_f32(&r, v);
        e.exc = r.exc;
        if (to_dbl) { s->exc |= e.exc & 0x3F; return out; }
        r.exc = unmasked_ou(s, r.exc);
        if ((r.exc & F80_TINY) && (s->masks & MX_UE) && s->ftz) {
            s->exc |= MX_UE | MX_PE | (r.exc & MX_DE);
            return out & 0x80000000u;
        }
        s->exc |= r.exc & 0x3F;
        return out;
    }
}

static void h_cvt(b32_cpu *c, const b32_insn *in)
{
    sse_env s;
    vec v, d, r;
    unsigned i, op = in->op;
    int trunc = in->imm != 0;
    memset(&v, 0, sizeof v);
    switch (op) {
    case C_SI2SS: case C_SI2SD:
        v.d[0] = in->mem ? b32_rd32(c, b32_ea(c, in)) : c->r[in->rm];
        break;
    case C_SS2SI: case C_SD2SI:
        src_get(c, in, &v, op == C_SS2SI ? 4 : 8);
        break;
    case C_PI2PS: case C_PI2PD:
        mmx_check(c);
        src_get(c, in, &v, 8);
        if (!in->mem) mmx_enter(c);
        break;
    case C_PS2PI: case C_PD2PI:
        mmx_check(c);
        src_get(c, in, &v, op == C_PS2PI ? 8 : 16);
        break;
    case C_SS2SD: src_get(c, in, &v, 4); break;
    case C_SD2SS: case C_PS2PD: case C_DQ2PD: src_get(c, in, &v, 8); break;
    default: src_get(c, in, &v, 16); break;
    }
    sse_begin(c, &s);
    x_get(c, in->reg, &d);
    r = d;
    switch (op) {
    case C_SI2SS: r.d[0] = (uint32_t)i2f(&s, 0, (int32_t)v.d[0]); break;
    case C_SI2SD: r.q[0] = i2f(&s, 1, (int32_t)v.d[0]); break;
    case C_SS2SI: case C_SD2SI: {
        uint32_t res = f2i(&s, op == C_SD2SI, op == C_SD2SI ? v.q[0] : v.d[0], trunc);
        sse_end(c, &s);
        c->r[in->reg] = res;
        return;
    }
    case C_PI2PS:
        r.d[0] = (uint32_t)i2f(&s, 0, (int32_t)v.d[0]);
        r.d[1] = (uint32_t)i2f(&s, 0, (int32_t)v.d[1]);
        break;
    case C_PI2PD:
        r.q[0] = i2f(&s, 1, (int32_t)v.d[0]);
        r.q[1] = i2f(&s, 1, (int32_t)v.d[1]);
        break;
    case C_PS2PI: case C_PD2PI: {
        vec m;
        int dbl = op == C_PD2PI;
        m.q[1] = 0;
        m.d[0] = f2i(&s, dbl, lane(&v, dbl, 0), trunc);
        m.d[1] = f2i(&s, dbl, lane(&v, dbl, 1), trunc);
        mmx_enter(c);                  /* the transition happens even if #XM follows */
        sse_end(c, &s);
        mm_set(c, in->reg, m.q[0]);
        return;
    }
    case C_SS2SD: r.q[0] = f2f(&s, 1, v.d[0]); break;
    case C_SD2SS: r.d[0] = (uint32_t)f2f(&s, 0, v.q[0]); break;
    case C_PS2PD:
        r.q[0] = f2f(&s, 1, v.d[0]);
        r.q[1] = f2f(&s, 1, v.d[1]);
        break;
    case C_PD2PS:
        r.d[0] = (uint32_t)f2f(&s, 0, v.q[0]);
        r.d[1] = (uint32_t)f2f(&s, 0, v.q[1]);
        r.q[1] = 0;
        break;
    case C_DQ2PS: for (i = 0; i < 4; i++) r.d[i] = (uint32_t)i2f(&s, 0, (int32_t)v.d[i]); break;
    case C_PS2DQ: for (i = 0; i < 4; i++) r.d[i] = f2i(&s, 0, v.d[i], trunc); break;
    case C_DQ2PD:
        r.q[0] = i2f(&s, 1, (int32_t)v.d[0]);
        r.q[1] = i2f(&s, 1, (int32_t)v.d[1]);
        break;
    default:                                       /* C_PD2DQ */
        r.d[0] = f2i(&s, 1, v.q[0], trunc);
        r.d[1] = f2i(&s, 1, v.q[1], trunc);
        r.q[1] = 0;
        break;
    }
    sse_end(c, &s);
    x_set(c, in->reg, &r);
}

/* ---- decoding ------------------------------------------------------------------ */

#define SEL(f, o, flags) do { in->fn = (f); in->op = (uint8_t)(o); in->imm2 = (flags); return 0; } while (0)

int b32_simd_has_imm8(unsigned op)
{
    return op == 0x70 || op == 0x71 || op == 0x72 || op == 0x73 || op == 0xC2 || op == 0xC4 ||
           op == 0xC5 || op == 0xC6;
}

int b32_simd_opcode(unsigned op)
{
    return (op >= 0x10 && op <= 0x17) || (op >= 0x28 && op <= 0x2F) || (op >= 0x50 && op <= 0x7F) ||
           (op >= 0xC2 && op <= 0xC6) || op >= 0xD0;
}

/* Picks the handler for 0F op with mandatory prefix pfx (0 none, 1 66,
 * 2 F2, 3 F3), after the ModRM byte and any imm8 are decoded. Returns 1
 * for an undefined combination (the handler is then #UD). */
int b32_simd_select(b32_insn *in, unsigned op, unsigned pfx)
{
    static const uint8_t pint_tab[0x30] = {
        /* D0 */ 0xFF, P_SRLW, P_SRLD, P_SRLQ, P_ADDQ, P_MULLW, 0xFF, 0xFF,
        /* D8 */ P_SUBUSB, P_SUBUSW, P_MINUB, P_AND, P_ADDUSB, P_ADDUSW, P_MAXUB, P_ANDN,
        /* E0 */ P_AVGB, P_SRAW, P_SRAD, P_AVGW, P_MULHUW, P_MULHW, 0xFF, 0xFF,
        /* E8 */ P_SUBSB, P_SUBSW, P_MINSW, P_OR, P_ADDSB, P_ADDSW, P_MAXSW, P_XOR,
        /* F0 */ 0xFF, P_SLLW, P_SLLD, P_SLLQ, P_MULUDQ, P_MADDWD, P_SADBW, 0xFF,
        /* F8 */ P_SUBB, P_SUBW, P_SUBD, P_SUBQ, P_ADDB, P_ADDW, P_ADDD, 0xFF,
    };
    static const uint8_t pint_6x[0x10] = {
        P_UNPLBW, P_UNPLWD, P_UNPLDQ, P_PACKSSWB, P_CMPGTB, P_CMPGTW, P_CMPGTD, P_PACKUSWB,
        P_UNPHBW, P_UNPHWD, P_UNPHDQ, P_PACKSSDW, P_UNPLQDQ, P_UNPHQDQ, 0xFF, 0xFF,
    };
    unsigned x = pfx == 1 ? (V_X | V_AL) : 0;    /* 66: the xmm form of an MMX instruction */
    unsigned fp = pfx == 0 ? 0 : pfx == 1 ? V_DBL : pfx == 2 ? (V_DBL | V_SCAL) : V_SCAL;
    unsigned fpx = V_X | ((fp & V_SCAL) ? 0 : V_AL) | fp;
    in->fn = b32_h_ud;

    /* packed integer, MMX and SSE2 forms */
    if (op >= 0xD0 && pint_tab[op - 0xD0] != 0xFF && pfx <= 1)
        SEL(h_pint, pint_tab[op - 0xD0], x);
    if (op >= 0x60 && op <= 0x6D && pint_6x[op - 0x60] != 0xFF && pfx <= 1) {
        if (op >= 0x6C && pfx != 1) return 1;
        SEL(h_pint, pint_6x[op - 0x60], x);
    }
    if (op >= 0x74 && op <= 0x76 && pfx <= 1) SEL(h_pint, P_CMPEQB + (op - 0x74), x);

    switch (op) {
    case 0x10: case 0x11: {
        static const uint8_t ld[4] = { M_LOAD16, M_LOAD16, M_MOVSD, M_MOVSS };
        static const uint8_t st[4] = { M_STORE16, M_STORE16, M_MOVSD_ST, M_MOVSS_ST };
        SEL(h_mov, op == 0x10 ? ld[pfx] : st[pfx], V_X);
    }
    case 0x12: case 0x16:
        if (pfx > 1 || (pfx == 1 && !in->mem)) return 1;
        SEL(h_mov, op == 0x12 ? M_MOVLP : M_MOVHP, V_X);
    case 0x13: case 0x17:
        if (pfx > 1 || !in->mem) return 1;
        SEL(h_mov, op == 0x13 ? M_MOVLP_ST : M_MOVHP_ST, V_X);
    case 0x14: case 0x15:
        if (pfx > 1) return 1;
        SEL(h_pint, pfx ? (op == 0x14 ? P_UNPLQDQ : P_UNPHQDQ) : (op == 0x14 ? P_UNPLDQ : P_UNPHDQ), V_X | V_AL);
    case 0x28: if (pfx > 1) return 1; SEL(h_mov, M_LOAD16, V_X | V_AL);
    case 0x29: if (pfx > 1) return 1; SEL(h_mov, M_STORE16, V_X | V_AL);
    case 0x2B: if (pfx > 1 || !in->mem) return 1; SEL(h_mov, M_STORE16, V_X | V_AL);
    case 0x2A: {
        static const uint8_t k[4] = { C_PI2PS, C_PI2PD, C_SI2SD, C_SI2SS };
        in->imm = 0;
        SEL(h_cvt, k[pfx], V_X | (pfx < 2 ? V_SRCMM : 0));
    }
    case 0x2C: case 0x2D: {
        static const uint8_t k[4] = { C_PS2PI, C_PD2PI, C_SD2SI, C_SS2SI };
        in->imm = op == 0x2C;
        SEL(h_cvt, k[pfx], V_X | (pfx == 1 ? V_AL : 0));
    }
    case 0x2E: case 0x2F:
        if (pfx > 1) return 1;
        SEL(h_comis, op == 0x2E, V_X | (pfx ? V_DBL : 0));
    case 0x50:
        if (pfx > 1 || in->mem) return 1;
        SEL(h_movmsk, pfx ? 8 : 4, V_X);
    case 0x51: SEL(h_farith, F_SQRT, fpx);
    case 0x52: case 0x53:
        if (fp & V_DBL) return 1;
        SEL(h_farith, op == 0x52 ? F_RSQRT : F_RCP, fpx);
    case 0x54: case 0x55: case 0x56: case 0x57:
        if (pfx > 1) return 1;
        SEL(h_pint, op == 0x54 ? P_AND : op == 0x55 ? P_ANDN : op == 0x56 ? P_OR : P_XOR, V_X | V_AL);
    case 0x58: SEL(h_farith, F_ADD, fpx);
    case 0x59: SEL(h_farith, F_MUL, fpx);
    case 0x5C: SEL(h_farith, F_SUB, fpx);
    case 0x5D: SEL(h_farith, F_MIN, fpx);
    case 0x5E: SEL(h_farith, F_DIV, fpx);
    case 0x5F: SEL(h_farith, F_MAX, fpx);
    case 0x5A: {
        static const uint8_t k[4] = { C_PS2PD, C_PD2PS, C_SD2SS, C_SS2SD };
        in->imm = 0;
        SEL(h_cvt, k[pfx], V_X | (pfx == 1 ? V_AL : 0));
    }
    case 0x5B:
        if (pfx == 2) return 1;
        in->imm = pfx == 3;
        SEL(h_cvt, pfx == 0 ? C_DQ2PS : C_PS2DQ, V_X | V_AL);
    case 0xE6:
        if (pfx == 0) return 1;
        in->imm = pfx == 1;
        SEL(h_cvt, pfx == 3 ? C_DQ2PD : C_PD2DQ, V_X | (pfx != 3 ? V_AL : 0));
    case 0x6E: if (pfx > 1) return 1; SEL(h_mov, M_MOVD_LOAD, pfx ? V_X : 0);
    case 0x7E:
        if (pfx == 3) SEL(h_mov, M_MOVQ_X, V_X);
        if (pfx > 1) return 1;
        SEL(h_mov, M_MOVD_STORE, pfx ? V_X : 0);
    case 0x6F:
        if (pfx == 2) return 1;
        if (pfx == 0) SEL(h_mov, M_MOVQ_MM, 0);
        SEL(h_mov, M_LOAD16, V_X | (pfx == 1 ? V_AL : 0));
    case 0x7F:
        if (pfx == 2) return 1;
        if (pfx == 0) SEL(h_mov, M_MOVQ_MM_ST, 0);
        SEL(h_mov, M_STORE16, V_X | (pfx == 1 ? V_AL : 0));
    case 0xE7:
        if (pfx > 1 || !in->mem) return 1;
        if (pfx == 0) SEL(h_mov, M_MOVQ_MM_ST, 0);
        SEL(h_mov, M_STORE16, V_X | V_AL);
    case 0xC3: if (pfx || !in->mem) return 1; SEL(h_mov, M_MOVNTI, 0);
    case 0xD6:
        if (pfx == 1) SEL(h_mov, M_MOVQ_X_ST, V_X);
        if (in->mem || pfx == 0) return 1;
        SEL(h_mov, pfx == 3 ? M_MOVQ2DQ : M_MOVDQ2Q, V_X);
    case 0xD7: if (pfx > 1 || in->mem) return 1; SEL(h_movmsk, 1, pfx ? V_X : 0);
    case 0xF7: if (pfx > 1 || in->mem) return 1; SEL(h_maskmov, 0, pfx ? V_X : 0);
    case 0x70:
        if (pfx == 0) SEL(h_shuf, 0, 0);
        SEL(h_shuf, pfx == 1 ? 1 : pfx == 3 ? 2 : 3, V_X | V_AL);
    case 0xC6: if (pfx > 1) return 1; SEL(h_shuf, pfx ? 5 : 4, V_X | V_AL);
    case 0x71: case 0x72: case 0x73: {
        unsigned r = in->reg, k;
        if (pfx > 1 || in->mem) return 1;
        if (op == 0x73 && pfx == 1 && (r == 3 || r == 7)) SEL(h_pshift_imm, r == 3 ? P_SRLDQ : P_SLLDQ, V_X);
        if (r != 2 && r != 4 && r != 6) return 1;
        if (op == 0x73 && r == 4) return 1;
        k = op == 0x71 ? (r == 2 ? P_SRLW : r == 4 ? P_SRAW : P_SLLW)
          : op == 0x72 ? (r == 2 ? P_SRLD : r == 4 ? P_SRAD : P_SLLD)
          : (r == 2 ? P_SRLQ : P_SLLQ);
        SEL(h_pshift_imm, k, pfx ? V_X : 0);
    }
    case 0x77: if (pfx) return 1; SEL(h_emms, 0, 0);          /* decoded without ModRM */
    case 0xC2: SEL(h_fcmp, 0, fpx);
    case 0xC4: if (pfx > 1) return 1; SEL(h_pextrw, 1, pfx ? V_X : 0);
    case 0xC5: if (pfx > 1 || in->mem) return 1; SEL(h_pextrw, 0, pfx ? V_X : 0);
    default: return 1;
    }
}

/* What the JIT needs to know to run an xmm instruction itself, with the
 * guest's xmm registers and MXCSR on the host (see simd.h); 0 for records
 * it leaves to their handlers. */
/* The MMX forms (on mm registers only). Their #MF check needs nothing:
 * the host's x87 holds the guest's only while no x87 exception is pending
 * or unmasked. */
static unsigned mmx_jit_class(const b32_insn *in)
{
    const unsigned mm = B32_SIMDJ_OK | B32_SIMDJ_MM;
    b32_handler h = in->fn;
    if (h == h_pint) return mm | 8u << 8;
    if (h == h_pshift_imm) return mm;
    if (h == h_shuf) return in->op ? 0 : mm | 8u << 8;                    /* pshufw */
    if (h == h_movmsk) return mm | B32_SIMDJ_GREG;                         /* pmovmskb */
    if (h == h_pextrw) return in->op ? mm | B32_SIMDJ_GRM | 2u << 8 : mm | B32_SIMDJ_GREG;
    if (h == h_emms) return mm;
    if (h == h_mov) {
        switch (in->op) {
        case M_MOVD_LOAD: return mm | B32_SIMDJ_GRM | 4u << 8;
        case M_MOVD_STORE: return mm | B32_SIMDJ_GRM | B32_SIMDJ_WR | 4u << 8;
        case M_MOVQ_MM: return mm | 8u << 8;
        case M_MOVQ_MM_ST: return mm | B32_SIMDJ_WR | 8u << 8;             /* movq, movntq */
        default: return 0;
        }
    }
    return 0;                                      /* maskmovq: the handler's */
}

static unsigned xmm_jit_class(const b32_insn *in);

unsigned b32_simd_jit_class(const b32_insn *in)
{
    unsigned k;
    if (!in->two_byte || !b32_simd_opcode(in->opcode)) return 0;
    if (!(in->imm2 & V_X)) return mmx_jit_class(in);
    k = xmm_jit_class(in);
    return k ? k | B32_SIMDJ_X : 0;
}

/* The xmm forms, and those with an xmm and an mm operand */
static unsigned xmm_jit_class(const b32_insn *in)
{
    unsigned f = in->imm2, al = (f & V_AL) ? B32_SIMDJ_AL : 0;
    b32_handler h = in->fn;
    if (h == h_cvt) {
        switch (in->op) {
        case C_PI2PS: case C_PI2PD: case C_PS2PI:
            return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_MM | 8u << 8;
        case C_PD2PI: return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_MM | al | 16u << 8;
        default: break;
        }
    }
    if (h == h_mov && (in->op == M_MOVQ2DQ || in->op == M_MOVDQ2Q)) return B32_SIMDJ_OK | B32_SIMDJ_MM;
    if (f & (V_SRCMM | V_DSTMM)) return 0;
    if (h == h_pint) return B32_SIMDJ_OK | al | 16u << 8;
    if (h == h_pshift_imm) return B32_SIMDJ_OK;
    if (h == h_shuf) return in->op ? B32_SIMDJ_OK | al | 16u << 8 : 0;
    if (h == h_movmsk) return B32_SIMDJ_OK | B32_SIMDJ_GREG;
    if (h == h_pextrw) return in->op ? B32_SIMDJ_OK | B32_SIMDJ_GRM | 2u << 8 : B32_SIMDJ_OK | B32_SIMDJ_GREG;
    if (h == h_farith)
        return in->op <= F_SQRT ? B32_SIMDJ_OK | B32_SIMDJ_FP | ((f & V_SCAL) ? 0 : al) | src_bytes(in) << 8 : 0;
    if (h == h_fcmp) return B32_SIMDJ_OK | B32_SIMDJ_FP | ((f & V_SCAL) ? 0 : al) | src_bytes(in) << 8;
    if (h == h_comis) return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_FLAGS | ((f & V_DBL) ? 8u : 4u) << 8;
    if (h == h_cvt) {
        switch (in->op) {
        case C_SI2SS: case C_SI2SD: return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_GRM | 4u << 8;
        case C_SS2SI: return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_GREG | 4u << 8;
        case C_SD2SI: return B32_SIMDJ_OK | B32_SIMDJ_FP | B32_SIMDJ_GREG | 8u << 8;
        case C_SS2SD: return B32_SIMDJ_OK | B32_SIMDJ_FP | 4u << 8;
        case C_SD2SS: case C_PS2PD: case C_DQ2PD: return B32_SIMDJ_OK | B32_SIMDJ_FP | 8u << 8;
        case C_PD2PS: case C_DQ2PS: case C_PS2DQ: case C_PD2DQ: return B32_SIMDJ_OK | B32_SIMDJ_FP | al | 16u << 8;
        default: return 0;
        }
    }
    if (h == h_mov) {
        switch (in->op) {
        case M_LOAD16: return B32_SIMDJ_OK | al | 16u << 8;
        case M_STORE16: return B32_SIMDJ_OK | B32_SIMDJ_WR | al | 16u << 8;
        case M_MOVSS: return B32_SIMDJ_OK | 4u << 8;
        case M_MOVSS_ST: return B32_SIMDJ_OK | B32_SIMDJ_WR | 4u << 8;
        case M_MOVSD: case M_MOVLP: case M_MOVHP: case M_MOVQ_X: return B32_SIMDJ_OK | 8u << 8;
        case M_MOVSD_ST: case M_MOVLP_ST: case M_MOVHP_ST: case M_MOVQ_X_ST:
            return B32_SIMDJ_OK | B32_SIMDJ_WR | 8u << 8;
        case M_MOVD_LOAD: return B32_SIMDJ_OK | B32_SIMDJ_GRM | 4u << 8;
        case M_MOVD_STORE: return B32_SIMDJ_OK | B32_SIMDJ_GRM | B32_SIMDJ_WR | 4u << 8;
        default: return 0;
        }
    }
    return 0;
}

const b32_handler b32_h_smov = h_mov;
