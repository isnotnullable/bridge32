/*
 * Lazy evaluation of the x86 status flags.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Arithmetic instructions record their operands and result in cc_* and name
 * the operation in cc_op. The six status flags are derived only when an
 * instruction reads them (jcc, setcc, adc, pushf, ...). Most flag results are
 * overwritten before anything reads them, so this saves most of the work.
 */
#include "../b32_internal.h"

/* PF is set when the low byte of a result has an even number of 1 bits. */
#define P2(n) n, n ^ 4, n ^ 4, n
#define P4(n) P2(n), P2(n ^ 4), P2(n ^ 4), P2(n)
#define P6(n) P4(n), P4(n ^ 4), P4(n ^ 4), P4(n)
const uint8_t b32_parity_table[256] = { P6(4), P6(0), P6(0), P6(4) };
#undef P2
#undef P4
#undef P6

static const uint32_t size_mask[3] = { 0xFFu, 0xFFFFu, 0xFFFFFFFFu };
static const uint32_t size_sign[3] = { 0x80u, 0x8000u, 0x80000000u };

uint32_t b32_flags_status(const b32_cpu *c)
{
    uint32_t op = c->cc_op, kind, mask, sign, res, a, b, f = 0;
    if (op == B32_CC_EAGER) return c->eflags & B32_FLAGS_STATUS;
    kind = op & ~3u;
    if (kind == B32_CC_LAHF)
        return ((c->cc_res >> 8) & (B32_FLAGS_STATUS & 0xFFu)) | ((c->cc_res & 1u) ? B32_FLAG_OF : 0u);
    mask = size_mask[op & 3];
    sign = size_sign[op & 3];
    res = c->cc_res & mask;
    a = c->cc_a & mask;
    b = c->cc_b & mask;

    switch (kind) {
    case B32_CC_ADD:
        if (res < a) f |= B32_FLAG_CF;
        if ((a ^ res) & (b ^ res) & sign) f |= B32_FLAG_OF;
        f |= (a ^ b ^ res) & B32_FLAG_AF;
        break;
    case B32_CC_ADC:
        if (c->cc_cf ? res <= a : res < a) f |= B32_FLAG_CF;
        if ((a ^ res) & (b ^ res) & sign) f |= B32_FLAG_OF;
        f |= (a ^ b ^ res) & B32_FLAG_AF;
        break;
    case B32_CC_SUB:
        if (a < b) f |= B32_FLAG_CF;
        if ((a ^ b) & (a ^ res) & sign) f |= B32_FLAG_OF;
        f |= (a ^ b ^ res) & B32_FLAG_AF;
        break;
    case B32_CC_SBB:
        if (c->cc_cf ? a <= b : a < b) f |= B32_FLAG_CF;
        if ((a ^ b) & (a ^ res) & sign) f |= B32_FLAG_OF;
        f |= (a ^ b ^ res) & B32_FLAG_AF;
        break;
    case B32_CC_LOGIC:
        break;
    case B32_CC_INC:
        f |= c->cc_cf & B32_FLAG_CF;
        if (res == sign) f |= B32_FLAG_OF;
        if ((res & 0xF) == 0) f |= B32_FLAG_AF;
        break;
    case B32_CC_DEC:
        f |= c->cc_cf & B32_FLAG_CF;
        if (res == sign - 1) f |= B32_FLAG_OF;
        if ((res & 0xF) == 0xF) f |= B32_FLAG_AF;
        break;
    default:
        break;
    }
    if (res == 0) f |= B32_FLAG_ZF;
    if (res & sign) f |= B32_FLAG_SF;
    f |= b32_parity_table[res & 0xFF];
    return f;
}

uint32_t b32_get_cf(const b32_cpu *c)
{
    uint32_t op = c->cc_op, mask, a, b, res;
    switch (op & ~3u) {
    case B32_CC_EAGER: return c->eflags & 1u;
    case B32_CC_LAHF:  return (c->cc_res >> 8) & 1u;
    case B32_CC_LOGIC: return 0;
    case B32_CC_INC:
    case B32_CC_DEC:   return c->cc_cf & 1u;
    default: break;
    }
    mask = size_mask[op & 3];
    a = c->cc_a & mask;
    b = c->cc_b & mask;
    res = c->cc_res & mask;
    switch (op & ~3u) {
    case B32_CC_ADD: return res < a;
    case B32_CC_ADC: return c->cc_cf ? res <= a : res < a;
    case B32_CC_SUB: return a < b;
    case B32_CC_SBB: return c->cc_cf ? a <= b : a < b;
    default: return b32_flags_status(c) & 1u;
    }
}

static int eval_from_status(uint32_t f, unsigned cc)
{
    int r;
    switch (cc >> 1) {
    case 0: r = (f & B32_FLAG_OF) != 0; break;                       /* O  */
    case 1: r = (f & B32_FLAG_CF) != 0; break;                       /* B  */
    case 2: r = (f & B32_FLAG_ZF) != 0; break;                       /* E  */
    case 3: r = (f & (B32_FLAG_CF | B32_FLAG_ZF)) != 0; break;       /* BE */
    case 4: r = (f & B32_FLAG_SF) != 0; break;                       /* S  */
    case 5: r = (f & B32_FLAG_PF) != 0; break;                       /* P  */
    case 6: r = !(f & B32_FLAG_SF) != !(f & B32_FLAG_OF); break;     /* L  */
    default: r = (f & B32_FLAG_ZF) || (!(f & B32_FLAG_SF) != !(f & B32_FLAG_OF)); break; /* LE */
    }
    return r ^ (int)(cc & 1);
}

int b32_cond(const b32_cpu *c, unsigned cc)
{
    /* Fast paths for the overwhelmingly common cmp/test + jcc pairs. */
    if (c->cc_op == (B32_CC_SUB | 2)) {
        uint32_t a = c->cc_a, b = c->cc_b;
        int r;
        switch (cc >> 1) {
        case 1: r = a < b; break;
        case 2: r = a == b; break;
        case 3: r = a <= b; break;
        case 6: r = (int32_t)a < (int32_t)b; break;
        case 7: r = (int32_t)a <= (int32_t)b; break;
        default: return eval_from_status(b32_flags_status(c), cc);
        }
        return r ^ (int)(cc & 1);
    }
    if (c->cc_op == (B32_CC_LOGIC | 2)) {
        int32_t v = (int32_t)c->cc_res;
        int r;
        switch (cc >> 1) {
        case 0: r = 0; break;
        case 1: r = 0; break;
        case 2: r = v == 0; break;
        case 3: r = v == 0; break;
        case 4: r = v < 0; break;
        case 6: r = v < 0; break;
        case 7: r = v <= 0; break;
        default: return eval_from_status(b32_flags_status(c), cc);
        }
        return r ^ (int)(cc & 1);
    }
    return eval_from_status(b32_flags_status(c), cc);
}
