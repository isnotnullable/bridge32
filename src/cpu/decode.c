/*
 * x86-32 instruction decoder: guest bytes to b32_insn records.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written from the opcode maps in the Intel SDM, volume 2, appendix A. The
 * decoder does all prefix, ModRM/SIB and immediate work once; handlers only
 * read the record. Operand forms that need no runtime choice are resolved
 * here into a specialised handler.
 */
#include "ops.h"

#define T (&b32_ops_tab)

typedef struct {
    b32_cpu *c;
    uint32_t start;
    uint32_t pos;
    int fault;          /* set when a fetch hit a non-executable page */
    uint32_t fault_addr;
} fetch_t;

static uint32_t fb(fetch_t *f)
{
    uint32_t a = f->pos;
    if (f->fault) return 0;
    if (f->pos - f->start >= 15) { f->pos++; return 0; }   /* too long: caught later */
    if (!(f->c->pflags[a >> 12] & B32_PF_X)) {
        f->fault = 1;
        f->fault_addr = a;
        return 0;
    }
    f->pos++;
    return f->c->mbase[a];
}
static uint32_t fw(fetch_t *f) { uint32_t lo = fb(f); return lo | fb(f) << 8; }
static uint32_t fd(fetch_t *f) { uint32_t lo = fw(f); return lo | fw(f) << 16; }
static uint32_t sx8(uint32_t v) { return (uint32_t)(int32_t)(int8_t)v; }
static uint32_t sx16(uint32_t v) { return (uint32_t)(int32_t)(int16_t)v; }

/* Immediate of operand size: 2 or 4 bytes. */
static uint32_t fiz(fetch_t *f, unsigned osz) { return osz == 2 ? fw(f) : fd(f); }

typedef struct {
    unsigned osz;      /* 2 or 4 */
    int asz16;
    int seg_ovr;       /* -1 or segment index */
    int rep;           /* 0, 1 = F3, 2 = F2 */
} pfx_t;

static void modrm(fetch_t *f, b32_insn *o, const pfx_t *p)
{
    uint32_t m = fb(f), mod = m >> 6, rm = m & 7;
    int ss_default = 0;
    o->reg = (uint8_t)((m >> 3) & 7);
    if (mod == 3) {
        o->mem = 0;
        o->rm = (uint8_t)rm;
        return;
    }
    o->mem = 1;
    if (p->asz16) {
        static const uint8_t b16[8] = { B32_EBX, B32_EBX, B32_EBP, B32_EBP, B32_ESI, B32_EDI, B32_EBP, B32_EBX };
        static const uint8_t i16[8] = { B32_ESI, B32_EDI, B32_ESI, B32_EDI, B32_NOREG, B32_NOREG, B32_NOREG, B32_NOREG };
        o->asz16 = 1;
        if (mod == 0 && rm == 6) {
            o->base = B32_NOREG; o->index = B32_NOREG;
            o->disp = fw(f);
        } else {
            o->base = b16[rm]; o->index = i16[rm];
            ss_default = (rm == 2 || rm == 3 || rm == 6);
            if (mod == 1) o->disp = sx8(fb(f));
            else if (mod == 2) o->disp = sx16(fw(f));
        }
    } else {
        o->base = (uint8_t)rm; o->index = B32_NOREG;
        if (rm == 4) {
            uint32_t sib = fb(f), idx = (sib >> 3) & 7;
            o->scale = (uint8_t)(sib >> 6);
            o->index = idx == 4 ? B32_NOREG : (uint8_t)idx;
            o->base = (uint8_t)(sib & 7);
            if (o->base == B32_EBP && mod == 0) { o->base = B32_NOREG; o->disp = fd(f); }
        } else if (rm == 5 && mod == 0) {
            o->base = B32_NOREG;
            o->disp = fd(f);
        }
        if (mod == 1) o->disp = sx8(fb(f));
        else if (mod == 2) o->disp = fd(f);
        ss_default = (o->base == B32_ESP || o->base == B32_EBP);
    }
    if (o->index == B32_NOREG) o->scale = 0;
    o->seg = (uint8_t)(p->seg_ovr >= 0 ? p->seg_ovr : ss_default ? B32_SS : B32_DS);
}

/* Size index for "v" operands: 1 for 16-bit, 2 for 32-bit. */
static unsigned szv(const pfx_t *p) { return p->osz == 2 ? 1 : 2; }

/* Returns 1 for instructions that end a block. */
static int decode_two(fetch_t *f, b32_insn *o, const pfx_t *p)
{
    uint32_t op = fb(f);
    unsigned v = szv(p);
    o->opcode = (uint8_t)op;
    o->two_byte = 1;

    if (op >= 0x40 && op <= 0x4F) {
        modrm(f, o, p);
        o->op = (uint8_t)(op & 0xF);
        o->fn = T->cmovcc[v][o->mem];
        return 0;
    }
    if (op >= 0x80 && op <= 0x8F) {
        uint32_t rel = p->osz == 2 ? sx16(fw(f)) : fd(f);
        uint32_t next = f->pos;
        o->op = (uint8_t)(op & 0xF);
        o->imm = next + rel;
        if (p->osz == 2) o->imm &= 0xFFFF;
        o->fn = T->jcc;
        return 1;
    }
    if (op >= 0x90 && op <= 0x9F) {
        modrm(f, o, p);
        o->op = (uint8_t)(op & 0xF);
        o->fn = T->setcc[o->mem];
        return 0;
    }
    if (op >= 0xC8 && op <= 0xCF) {
        o->reg = (uint8_t)(op & 7);
        o->fn = T->bswap;
        return 0;
    }
    if (op == 0x0D || (op >= 0x18 && op <= 0x1F)) {   /* prefetch / hint nops */
        modrm(f, o, p);
        o->fn = T->nop;
        return 0;
    }

    if (b32_simd_opcode(op)) {
        unsigned pfx = p->rep == 1 ? 3 : p->rep == 2 ? 2 : p->osz == 2 ? 1 : 0;
        o->rep = (uint8_t)p->rep;                    /* the JIT emits the prefix again */
        if (op != 0x77) modrm(f, o, p);              /* emms has no ModRM */
        if (b32_simd_has_imm8(op)) o->imm = fb(f);
        return b32_simd_select(o, op, pfx);
    }

    switch (op) {
    case 0x0B: o->fn = b32_h_ud; return 1;                       /* ud2 */
    case 0x3F: o->imm = fd(f); o->fn = T->hle; return 1;         /* bridge32 HLE trap */
    case 0x31: o->fn = T->rdtsc; return 0;
    case 0xA2: o->fn = T->cpuid; return 0;
    case 0xA0: o->reg = B32_FS; o->fn = T->push_seg[v]; return 0;
    case 0xA1: o->reg = B32_FS; o->fn = T->pop_seg[v]; return 0;
    case 0xA8: o->reg = B32_GS; o->fn = T->push_seg[v]; return 0;
    case 0xA9: o->reg = B32_GS; o->fn = T->pop_seg[v]; return 0;
    case 0xA3: case 0xAB: case 0xB3: case 0xBB:
        modrm(f, o, p);
        o->op = (uint8_t)(op == 0xA3 ? 0 : op == 0xAB ? 1 : op == 0xB3 ? 2 : 3);
        o->fn = T->bt_rm_r[v][o->mem];
        return 0;
    case 0xA4: case 0xA5: case 0xAC: case 0xAD:
        modrm(f, o, p);
        o->op = (uint8_t)(op >= 0xAC);
        if (op & 1) o->imm2 = 1; else o->imm = fb(f);
        o->fn = T->shld[v][o->mem];
        return 0;
    case 0xAF:
        modrm(f, o, p);
        o->op = 0;
        o->fn = T->imul_r_rm[v][o->mem];
        return 0;
    case 0xB0: case 0xB1:
        modrm(f, o, p);
        o->fn = T->cmpxchg[op == 0xB0 ? 0 : v][o->mem];
        return 0;
    case 0xB6: case 0xB7: case 0xBE: case 0xBF:
        modrm(f, o, p);
        if (op & 8) o->fn = T->movsx[op & 1][v][o->mem];
        else        o->fn = T->movzx[op & 1][v][o->mem];
        return 0;
    case 0xBA:
        modrm(f, o, p);
        o->imm = fb(f);
        if (o->reg < 4) { o->fn = b32_h_ud; return 1; }
        o->op = (uint8_t)(o->reg - 4);
        o->fn = T->bt_rm_i[v][o->mem];
        return 0;
    case 0xBC: case 0xBD:
        modrm(f, o, p);
        o->op = (uint8_t)(op & 1);
        o->fn = T->bsf[v][o->mem];
        return 0;
    case 0xC0: case 0xC1:
        modrm(f, o, p);
        o->fn = T->xadd[op == 0xC0 ? 0 : v][o->mem];
        return 0;
    case 0xC7:
        modrm(f, o, p);
        if (o->reg != 1 || !o->mem) { o->fn = b32_h_ud; return 1; }
        o->fn = T->cmpxchg8b;
        return 0;
    case 0xAE:
        modrm(f, o, p);
        if (!o->mem) {
            /* lfence mfence sfence (E8, F0, F8): nothing to order here */
            if (o->reg >= 5) { o->fn = T->nop; return 0; }
            o->fn = b32_h_ud;
            return 1;
        }
        switch (o->reg) {
        case 0: o->fn = b32_h_fxsave; return 0;
        case 1: o->fn = b32_h_fxrstor; return 0;
        case 2: o->fn = b32_h_ldmxcsr; return 0;
        case 3: o->fn = b32_h_stmxcsr; return 0;
        case 7: o->fn = T->nop; return 0;           /* clflush */
        default: o->fn = b32_h_ud; return 1;
        }
    default:
        o->fn = b32_h_ud;
        return 1;
    }
}

int b32_decode(b32_cpu *c, uint32_t eip, b32_insn *o)
{
    fetch_t f;
    pfx_t p;
    uint32_t op;
    unsigned v;
    int end = 0, rep = 0;

    memset(o, 0, sizeof *o);
    o->addr = eip;
    o->base = B32_NOREG;
    o->index = B32_NOREG;
    o->seg = B32_DS;
    f.c = c; f.start = eip; f.pos = eip; f.fault = 0; f.fault_addr = 0;
    p.osz = 4; p.asz16 = 0; p.seg_ovr = -1; p.rep = 0;

    for (;;) {
        op = fb(&f);
        switch (op) {
        case 0x26: p.seg_ovr = B32_ES; continue;
        case 0x2E: p.seg_ovr = B32_CS; continue;
        case 0x36: p.seg_ovr = B32_SS; continue;
        case 0x3E: p.seg_ovr = B32_DS; continue;
        case 0x64: p.seg_ovr = B32_FS; continue;
        case 0x65: p.seg_ovr = B32_GS; continue;
        case 0x66: p.osz = 2; continue;
        case 0x67: p.asz16 = 1; continue;
        case 0xF0: continue;                 /* lock: guest threads take turns (loader/thread.c) */
        case 0xF2: rep = 2; continue;
        case 0xF3: rep = 1; continue;
        default: break;
        }
        break;
    }
    if (f.fault) goto fault;

    v = szv(&p);
    o->osz = (uint8_t)p.osz;
    o->asz16 = (uint8_t)p.asz16;
    o->opcode = (uint8_t)op;
    if (p.seg_ovr >= 0) o->seg = (uint8_t)p.seg_ovr;

    if (op == 0x0F) {
        p.rep = rep;
        end = decode_two(&f, o, &p);
        goto done;
    }

    /* ALU block 00-3F, forms 0-5 */
    if (op < 0x40 && (op & 7) < 6) {
        unsigned aop = op >> 3;
        switch (op & 7) {
        case 0: modrm(&f, o, &p); o->fn = T->alu_rm_r[aop][0][o->mem]; break;
        case 1: modrm(&f, o, &p); o->fn = T->alu_rm_r[aop][v][o->mem]; break;
        case 2: modrm(&f, o, &p); o->fn = T->alu_r_rm[aop][0][o->mem]; break;
        case 3: modrm(&f, o, &p); o->fn = T->alu_r_rm[aop][v][o->mem]; break;
        case 4: o->rm = 0; o->imm = fb(&f); o->fn = T->alu_rm_i[aop][0][0]; break;
        default: o->rm = 0; o->imm = fiz(&f, p.osz); o->fn = T->alu_rm_i[aop][v][0]; break;
        }
        goto done;
    }
    if (op >= 0x40 && op <= 0x4F) {
        o->reg = (uint8_t)(op & 7);
        o->fn = op < 0x48 ? T->inc_r[v] : T->dec_r[v];
        goto done;
    }
    if (op >= 0x50 && op <= 0x5F) {
        o->reg = (uint8_t)(op & 7);
        o->fn = op < 0x58 ? T->push_r[v] : T->pop_r[v];
        goto done;
    }
    if (op >= 0x70 && op <= 0x7F) {
        uint32_t rel = sx8(fb(&f));
        o->op = (uint8_t)(op & 0xF);
        o->imm = f.pos + rel;
        if (p.osz == 2) o->imm &= 0xFFFF;
        o->fn = T->jcc;
        end = 1;
        goto done;
    }
    if (op >= 0x91 && op <= 0x97) {
        o->reg = (uint8_t)(op & 7);
        o->fn = T->xchg_eax_r[v];
        goto done;
    }
    if (op >= 0xB0 && op <= 0xBF) {
        o->reg = (uint8_t)(op & 7);
        if (op < 0xB8) { o->imm = fb(&f); o->fn = T->mov_r_i[0]; }
        else { o->imm = fiz(&f, p.osz); o->fn = T->mov_r_i[v]; }
        goto done;
    }
    if (op >= 0xD8 && op <= 0xDF) {
        uint32_t at = f.pos;
        modrm(&f, o, &p);
        if (f.fault) goto fault;
        b32_x87_select(o, op, c->mbase[at]);
        goto done;
    }

    switch (op) {
    case 0x06: case 0x0E: case 0x16: case 0x1E:
        o->reg = (uint8_t)(op >> 3);
        o->fn = T->push_seg[v];
        break;
    case 0x07: case 0x17: case 0x1F:
        o->reg = (uint8_t)(op >> 3);
        o->fn = T->pop_seg[v];
        break;
    case 0x27: o->fn = T->daa; break;
    case 0x2F: o->fn = T->das; break;
    case 0x37: o->fn = T->aaa; break;
    case 0x3F: o->fn = T->aas; break;
    case 0x60: o->fn = T->pusha[v]; break;
    case 0x61: o->fn = T->popa[v]; break;
    case 0x62:
        modrm(&f, o, &p);
        if (!o->mem) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = T->bound[v];
        end = 1;
        break;
    case 0x68: o->imm = fiz(&f, p.osz); o->fn = T->push_i[v]; break;
    case 0x6A: o->imm = sx8(fb(&f)); o->fn = T->push_i[v]; break;
    case 0x69: case 0x6B:
        modrm(&f, o, &p);
        o->imm = op == 0x69 ? fiz(&f, p.osz) : sx8(fb(&f));
        o->op = 1;
        o->fn = T->imul_r_rm[v][o->mem];
        break;
    case 0x80: case 0x82:
        modrm(&f, o, &p);
        o->imm = fb(&f);
        o->fn = T->alu_rm_i[o->reg][0][o->mem];
        break;
    case 0x81:
        modrm(&f, o, &p);
        o->imm = fiz(&f, p.osz);
        o->fn = T->alu_rm_i[o->reg][v][o->mem];
        break;
    case 0x83:
        modrm(&f, o, &p);
        o->imm = sx8(fb(&f));
        o->fn = T->alu_rm_i[o->reg][v][o->mem];
        break;
    case 0x84: modrm(&f, o, &p); o->fn = T->test_rm_r[0][o->mem]; break;
    case 0x85: modrm(&f, o, &p); o->fn = T->test_rm_r[v][o->mem]; break;
    case 0x86: modrm(&f, o, &p); o->fn = T->xchg_rm_r[0][o->mem]; break;
    case 0x87: modrm(&f, o, &p); o->fn = T->xchg_rm_r[v][o->mem]; break;
    case 0x88: modrm(&f, o, &p); o->fn = T->mov_rm_r[0][o->mem]; break;
    case 0x89: modrm(&f, o, &p); o->fn = T->mov_rm_r[v][o->mem]; break;
    case 0x8A: modrm(&f, o, &p); o->fn = T->mov_r_rm[0][o->mem]; break;
    case 0x8B: modrm(&f, o, &p); o->fn = T->mov_r_rm[v][o->mem]; break;
    case 0x8C:
        modrm(&f, o, &p);
        if (o->reg > 5) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = T->mov_rm_seg[o->mem];
        break;
    case 0x8D:
        modrm(&f, o, &p);
        if (!o->mem) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = T->lea[v];
        break;
    case 0x8E:
        modrm(&f, o, &p);
        if (o->reg > 5 || o->reg == B32_CS) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = T->mov_seg_rm[o->mem];
        break;
    case 0x8F:
        modrm(&f, o, &p);
        if (o->reg != 0) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = T->pop_rm[v][o->mem];
        break;
    case 0x90: o->fn = T->nop; break;        /* nop, and pause with F3 */
    case 0x98: o->fn = T->cbw[v]; break;
    case 0x99: o->fn = T->cwd[v]; break;
    case 0x9B: o->fn = b32_h_fwait; break;
    case 0x9C: o->fn = T->pushf[v]; break;
    case 0x9D: o->fn = T->popf[v]; break;
    case 0x9E: o->fn = T->sahf; break;
    case 0x9F: o->fn = T->lahf; break;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3: {
        unsigned s = (op & 1) ? v : 0;
        o->disp = p.asz16 ? fw(&f) : fd(&f);
        o->fn = (op & 2) ? T->mov_moffs_store[s] : T->mov_moffs_load[s];
        break;
    }
    case 0xA4: case 0xA5: case 0xA6: case 0xA7:
    case 0xAA: case 0xAB: case 0xAC: case 0xAD: case 0xAE: case 0xAF: {
        static const int8_t kind[12] = { 0, 0, 1, 1, -1, -1, 2, 2, 3, 3, 4, 4 };
        unsigned s = (op & 1) ? v : 0;
        o->rep = (uint8_t)rep;
        o->fn = T->strop[kind[op - 0xA4]][s];
        break;
    }
    case 0xA8: o->rm = 0; o->imm = fb(&f); o->fn = T->test_rm_i[0][0]; break;
    case 0xA9: o->rm = 0; o->imm = fiz(&f, p.osz); o->fn = T->test_rm_i[v][0]; break;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3: {
        unsigned s = (op & 1) ? v : 0;
        modrm(&f, o, &p);
        o->op = o->reg;
        if (op <= 0xC1) o->imm = fb(&f);
        else if (op <= 0xD1) o->imm = 1;
        else o->imm2 = 1;
        o->fn = T->shift[s][o->mem];
        break;
    }
    case 0xC2: o->imm = fw(&f); o->fn = T->ret[v]; end = 1; break;
    case 0xC3: o->imm = 0; o->fn = T->ret[v]; end = 1; break;   /* rep ret too */
    case 0xC6: case 0xC7: {
        unsigned s = (op & 1) ? v : 0;
        modrm(&f, o, &p);
        if (o->reg != 0) { o->fn = b32_h_ud; end = 1; break; }
        o->imm = s ? fiz(&f, p.osz) : fb(&f);
        o->fn = T->mov_rm_i[s][o->mem];
        break;
    }
    case 0xC8: o->imm = fw(&f); o->imm2 = fb(&f); o->fn = T->enter[v]; break;
    case 0xC9: o->fn = T->leave[v]; break;
    case 0xCC: o->imm = 3; o->fn = T->int_n; end = 1; break;
    case 0xCD: o->imm = fb(&f); o->fn = T->int_n; end = 1; break;
    case 0xCE: o->fn = T->into; end = 1; break;
    case 0xD4: o->imm = fb(&f); o->fn = T->aam; break;
    case 0xD5: o->imm = fb(&f); o->fn = T->aad; break;
    case 0xD6: o->fn = T->salc; break;
    case 0xD7: o->fn = T->xlat; break;
    case 0xE0: case 0xE1: case 0xE2: case 0xE3: {
        uint32_t rel = sx8(fb(&f));
        o->op = (uint8_t)(op & 3);
        o->imm = f.pos + rel;
        if (p.osz == 2) o->imm &= 0xFFFF;
        o->fn = T->loop;
        end = 1;
        break;
    }
    case 0xE8: case 0xE9: {
        uint32_t rel = p.osz == 2 ? sx16(fw(&f)) : fd(&f);
        o->imm = f.pos + rel;
        if (p.osz == 2) o->imm &= 0xFFFF;
        o->fn = op == 0xE8 ? T->call[v] : T->jmp;
        end = 1;
        break;
    }
    case 0xEB: {
        uint32_t rel = sx8(fb(&f));
        o->imm = f.pos + rel;
        if (p.osz == 2) o->imm &= 0xFFFF;
        o->fn = T->jmp;
        end = 1;
        break;
    }
    case 0xF1: o->imm = 1; o->fn = T->int_n; end = 1; break;
    case 0xF4: o->fn = T->hlt; end = 1; break;
    case 0xF5: o->fn = T->cmc; break;
    case 0xF6: case 0xF7: {
        unsigned s = (op & 1) ? v : 0;
        modrm(&f, o, &p);
        if (o->reg < 2) {
            o->imm = s ? fiz(&f, p.osz) : fb(&f);
            o->fn = T->test_rm_i[s][o->mem];
        } else {
            o->op = o->reg;
            o->fn = T->grp3[s][o->mem];
        }
        break;
    }
    case 0xF8: o->fn = T->clc; break;
    case 0xF9: o->fn = T->stc; break;
    case 0xFC: o->fn = T->cld; break;
    case 0xFD: o->fn = T->std_; break;
    case 0xFE:
        modrm(&f, o, &p);
        if (o->reg > 1) { o->fn = b32_h_ud; end = 1; break; }
        o->fn = o->reg == 0 ? T->inc_rm[0][o->mem] : T->dec_rm[0][o->mem];
        break;
    case 0xFF:
        modrm(&f, o, &p);
        switch (o->reg) {
        case 0: o->fn = T->inc_rm[v][o->mem]; break;
        case 1: o->fn = T->dec_rm[v][o->mem]; break;
        case 2: o->fn = T->call_rm[v][o->mem]; end = 1; break;
        case 4: o->fn = T->jmp_rm[v][o->mem]; end = 1; break;
        case 6: o->fn = T->push_rm[v][o->mem]; break;
        case 3: case 5:
            if (!o->mem) { o->fn = b32_h_ud; end = 1; break; }
            o->fn = T->gp; end = 1; break;        /* far call/jmp */
        default: o->fn = b32_h_ud; end = 1; break;
        }
        break;
    /* privileged or far control transfer: #GP in user mode */
    case 0x6C: case 0x6D: case 0x6E: case 0x6F:
    case 0x9A: case 0xCA: case 0xCB: case 0xCF: case 0xEA:
    case 0xE4: case 0xE5: case 0xE6: case 0xE7:
    case 0xEC: case 0xED: case 0xEE: case 0xEF:
    case 0xFA: case 0xFB:
        o->fn = T->gp;
        end = 1;
        break;
    default:
        o->fn = b32_h_ud;
        end = 1;
        break;
    }

done:
    if (f.fault) goto fault;
    if (f.pos - f.start > 15) {      /* over-long instruction */
        o->fn = T->gp;
        end = 1;
    }
    o->len = (uint8_t)(f.pos - f.start);
    return end;

fault:
    o->imm = f.fault_addr;
    o->len = 0;
    return -1;
}
