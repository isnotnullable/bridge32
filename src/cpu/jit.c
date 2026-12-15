/*
 * x86-32 to x86-64 translation (the JIT).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Written for bridge32 from the Intel SDM (instruction encodings) and
 * Microsoft's x64 ABI documentation (calling convention, unwind data).
 *
 *   - A decoded block (b32_insn records, cpu.c) becomes one run of host
 *     code. Integer, SSE and x87 instructions are translated inline; every
 *     other record calls the interpreter's handler, so coverage is complete
 *     and both paths share one definition of each instruction.
 *   - Guest SSE and x87 arithmetic runs on the host's own units, with the
 *     guest's MXCSR and x87 state loaded while host code runs, and only
 *     while the guest masks every exception.
 *   - The guest registers live in host registers while host code runs:
 *     eax..edi in r8 r9 r10 r11 rsi rdi r14 r15. rbx holds the b32_cpu,
 *     r12 the instructions left before host code must stop, r13 the host
 *     address of guest address 0; rax rcx rdx and rbp are scratch. Guest registers are written back to the
 *     b32_cpu before every call into C and loaded again after it.
 *   - Memory accesses go through the guest view of guest memory (mem.c),
 *     whose host page protection follows the guest's, with no check at all.
 *     An access the guest may not make (or a write to a page translated
 *     code came from) faults on the host; the fault handler below finds the
 *     faulting host instruction in the trap table and continues at the
 *     slow path of its guest instruction. There the whole instruction runs
 *     through its handler, which does the access, raises the fault or does
 *     the self-modifying-code bookkeeping exactly as the interpreter would.
 *     Translated code changes no guest state before the last access of an
 *     instruction that can fault, so faults stay precise.
 *   - Where there is no guest view (other hosts, BRIDGE32_FASTMEM=0),
 *     translated code tests the page flags inline before each access, as
 *     the interpreter's fast path does, and takes the same slow path when
 *     the test fails.
 *   - Flags stay lazy in the b32_cpu (cc_op and the rest), so handlers and
 *     translated code mix freely. The translator also tracks whether the
 *     host's own flags equal the guest's at each point: cmp + jcc becomes
 *     cmp + jcc. Where they do not, it rebuilds them from the lazy state.
 *   - A block leaves by jumping to the next block's host code: directly,
 *     once the jump has been linked, or through a direct-mapped eip table.
 *     r12 counts the instructions left (jit_limit less the retired count,
 *     which is written back whenever C code may look). Each block first
 *     tests it, and subtracts its length when it leaves; budgets end a run
 *     of host code that way. Stops and writes to translated code set
 *     jit_limit to 0, which is looked at after handler calls, on backward
 *     jumps and on jumps through the table.
 *   - Instructions that may run a nested guest call (HLE traps) or end the
 *     run (int, hlt, faults decoded as instructions) are left to the run
 *     loop, which executes them with the interpreter after the host code.
 */
#if defined(__linux__) && !defined(_GNU_SOURCE)
#  define _GNU_SOURCE   /* REG_RIP */
#endif
#include "jit.h"
#include "ops.h"
#include "simd.h"

#if !B32_HOST_JIT

int b32_jit_create(b32_cpu *c) { (void)c; return 0; }
void b32_jit_destroy(b32_cpu *c) { (void)c; }
void b32_jit_flush(b32_cpu *c) { (void)c; }
int b32_jit_compile(b32_cpu *c, b32_block *b) { (void)c; (void)b; return 0; }
const b32_insn *b32_jit_run(b32_cpu *c, b32_block *b) { (void)c; (void)b; return NULL; }

#else

#include <stddef.h>
#include <stdlib.h>
#if defined(_WIN32)
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#  undef grp3   /* dlgs.h names dialog controls grp1..grp4 */
#else
#  include <sys/mman.h>
#  if defined(__linux__)
#    include <signal.h>
#    include <ucontext.h>
#  endif
#endif
/* host faults in translated code can be caught and continued */
#if defined(_WIN32) || defined(__linux__)
#  define B32_JIT_TRAPS 1
#else
#  define B32_JIT_TRAPS 0
#endif
#if defined(_MSC_VER)
#  include <intrin.h>
#else
#  include <cpuid.h>
#endif

#define T (&b32_ops_tab)

#define ARENA_SIZE (32u << 20)
#define TAB_BITS   16
#define TAB_SIZE   (1u << TAB_BITS)

enum { RAX, RCX, RDX, RBX, RSP, RBP, RSI, RDI, R8, R9, R10, R11, R12, R13, R14, R15 };
#if defined(_WIN32)
enum { ARG1 = RCX, ARG2 = RDX };
#else
enum { ARG1 = RDI, ARG2 = RSI };
#endif

/* host register of guest eax..edi */
static const uint8_t G[8] = { R8, R9, R10, R11, RSI, RDI, R14, R15 };

typedef struct { uint32_t eip, pad; void *code; } tab_ent;
typedef const b32_insn *(*enter_fn)(b32_cpu *c, void *code);

/* ---- translation state --------------------------------------------------- */

#define MAXL 1024
#define MAXF 2048
#define MAXS 512
#define MAXI 72          /* records per block: B32_BLOCK_MAX and the goto */
#define MAXT 512         /* trap sites per block */
enum { EV_W = 1, EV_O = 2 };

typedef struct { int base, index, scale; int32_t disp; } mop;

enum { ST_SLOW, ST_SLOW_EXIT, ST_XCHK, ST_STOP, ST_MX, ST_X87 };
/* ST_SLOW: x87 / mx say the host's x87 / MXCSR must hold the guest's
 * again after the handler; fpend is the record whose fip and fop are not
 * yet in the b32_cpu, or -1. */
typedef struct { int type, lab, back, i, remat, areg, nbytes, slow, x87, mx, fpend; } stub;

typedef struct jc {
    b32_cpu *c;
    struct b32_jit *J;
    b32_block *b;
    uint8_t *start, *p, *end;
    int full;             /* ran out of code space */
    int toomany;          /* ran out of labels, fixups or stubs */
    int hf_cf, hf_rest;   /* the host's CF / other status flags are the guest's */
    int sk;               /* cc_op known here, or -1 */
    int cur;              /* record being translated */
    int term;             /* it ends the block */
    int slow;             /* its slow-path stub, or -1 */
    int nlab, nfix, nstub;
    /* Fast memory: accesses go unchecked through the guest view (r13) and
     * every host instruction that makes one is a trap site, whose fault
     * continues at its record's slow path. istart: where the instruction
     * being emitted starts when it has a prefix; notrap: its accesses are
     * checked by other means. */
    int fast, istart, notrap, nsite;
    struct { int at, lab; } site[MAXT];
    /* Known at this point in the block: the host's x87 holds the guest's
     * (x87k) and the host's MXCSR the guest's (mxk). fpend is the last x87
     * record whose fip and fop are not yet stored, or -1. */
    int x87k, mxk, fpend;
    /* Dead lazy-flag stores. The first pass records, per record, whether
     * it stores the lazy flags (EV_W) or may look at them in memory
     * (EV_O: a handler call, a slow path, rebuilding the host flags, the
     * block's exit) and in which order; the second pass leaves out the
     * stores of a record whose flags the next record to touch them
     * overwrites before anything can look. */
    int pass;
    uint8_t ev_first[MAXI], ev_last[MAXI], dead[MAXI];
    int lab[MAXL];
    struct { int at, lab; } fix[MAXF];
    stub st[MAXS];
} jc;

typedef struct { uint32_t pc, to; } trap_ent;   /* arena offsets */

struct b32_jit {
    uint8_t *mem;
    size_t used, base_used;
    int fast;             /* guest memory through the guest view, unchecked */
    int slot;             /* in the fault handler's list of arenas, or -1 */
    trap_ent *trap;       /* by pc, ascending */
    size_t ntrap, captrap;
    uint8_t *enter, *exit, *exit_eip, *dispatch, *link, *call_fn, *mat_dyn, *mx_load, *x87_load;
    jc *scratch;
#if defined(_WIN32)
    RUNTIME_FUNCTION rf;
    int rf_added;
#endif
};

#define OFF(f)   ((int32_t)offsetof(b32_cpu, f))
#define O_R(i)   (OFF(r) + 4 * (int32_t)(i))
#define O_ICOUNT ((int32_t)(offsetof(b32_cpu, stats) + offsetof(b32_cpu_stats, instructions)))

#define SZB(sz)  ((sz) == 0 ? 1 : (sz) == 1 ? 2 : 4)
#define MASK(sz) ((sz) == 0 ? 0xFFu : (sz) == 1 ? 0xFFFFu : 0xFFFFFFFFu)

/* ---- emitter ------------------------------------------------------------- */

static void eb(jc *j, unsigned v)
{
    if (j->p < j->end) *j->p++ = (uint8_t)v;
    else j->full = 1;
}
static void e16(jc *j, uint32_t v) { eb(j, v & 0xFF); eb(j, (v >> 8) & 0xFF); }
static void e32(jc *j, uint32_t v) { e16(j, v & 0xFFFF); e16(j, v >> 16); }
static void e64(jc *j, uint64_t v) { e32(j, (uint32_t)v); e32(j, (uint32_t)(v >> 32)); }
static int pos(const jc *j) { return (int)(j->p - j->start); }

static mop M(int base, int32_t disp)
{
    mop m;
    m.base = base; m.index = -1; m.scale = 0; m.disp = disp;
    return m;
}
static mop MX(int base, int index, int scale, int32_t disp)
{
    mop m;
    m.base = base; m.index = index; m.scale = scale; m.disp = disp;
    return m;
}
#define CPU(off) M(RBX, (off))
/* guest memory at the guest address in host register a */
#define GMEM(a)  MX((a), R13, 0, 0)

enum { F_BR = 1, F_BM = 2, F_NOREX = 4 };

static void modrm_mem(jc *j, int reg, const mop *m)
{
    int b = m->base, x = m->index, mod;
    int32_t d = m->disp;
    if (b < 0) {   /* [index*scale + disp32] or [disp32] */
        eb(j, (unsigned)((reg & 7) << 3 | 4));
        eb(j, (unsigned)(m->scale << 6 | (x < 0 ? 4 : (x & 7)) << 3 | 5));
        e32(j, (uint32_t)d);
        return;
    }
    if (d == 0 && (b & 7) != 5) mod = 0;
    else if (d >= -128 && d <= 127) mod = 1;
    else mod = 2;
    if (x < 0 && (b & 7) != 4) {
        eb(j, (unsigned)(mod << 6 | (reg & 7) << 3 | (b & 7)));
    } else {
        eb(j, (unsigned)(mod << 6 | (reg & 7) << 3 | 4));
        eb(j, (unsigned)(m->scale << 6 | (x < 0 ? 4 : (x & 7)) << 3 | (b & 7)));
    }
    if (mod == 1) eb(j, (unsigned)d & 0xFF);
    else if (mod == 2) e32(j, (uint32_t)d);
}

/* One instruction: [66] [REX] opcode (nop bytes, first in the high byte)
 * ModRM [SIB] [disp]. osz is the operand size: 1, 2, 4 or 8. The r/m
 * operand is register rmr when m is NULL. Byte registers 4..7 mean
 * spl..dil (REX) unless F_NOREX asks for ah..bh. */
static void trap_site(jc *j, int at);

static void O(jc *j, int osz, unsigned opc, int nop, int reg, int rmr, const mop *m, int fl)
{
    unsigned rex = 0;
    int at = j->istart >= 0 ? j->istart : pos(j);
    j->istart = -1;
    if (m && m->index == R13 && j->fast && !j->notrap) trap_site(j, at);
    if (osz == 2) eb(j, 0x66);
    if (osz == 8) rex |= 0x48;
    if (reg & 8) rex |= 0x44;
    if (m) {
        if (m->index >= 0 && (m->index & 8)) rex |= 0x42;
        if (m->base >= 0 && (m->base & 8)) rex |= 0x41;
    } else if (rmr & 8) {
        rex |= 0x41;
    }
    if ((fl & F_BR) && reg >= 4 && reg < 8) rex |= 0x40;
    if ((fl & F_BM) && !m && rmr >= 4 && rmr < 8) rex |= 0x40;
    if (rex && !(fl & F_NOREX)) eb(j, rex);
    while (nop--) eb(j, (opc >> (8 * nop)) & 0xFF);
    if (m) modrm_mem(j, reg, m);
    else eb(j, (unsigned)(0xC0 | (reg & 7) << 3 | (rmr & 7)));
}

static int bf(int osz) { return osz == 1 ? F_BR | F_BM : 0; }
static int fits8(int osz, uint32_t v)
{
    int32_t s = osz == 2 ? (int32_t)(int16_t)v : (int32_t)v;
    return s >= -128 && s <= 127;
}
static void imm_osz(jc *j, int osz, uint32_t v)
{
    if (osz == 1) eb(j, v & 0xFF);
    else if (osz == 2) e16(j, v & 0xFFFF);
    else e32(j, v);
}

static void mov_rr(jc *j, int osz, int d, int s) { O(j, osz, osz == 1 ? 0x88 : 0x89, 1, s, d, NULL, bf(osz)); }
static void mov_rm(jc *j, int osz, int d, mop m) { O(j, osz, osz == 1 ? 0x8A : 0x8B, 1, d, -1, &m, bf(osz)); }
static void mov_mr(jc *j, int osz, mop m, int s) { O(j, osz, osz == 1 ? 0x88 : 0x89, 1, s, -1, &m, bf(osz)); }
static void mov_mi(jc *j, int osz, mop m, uint32_t v)
{
    O(j, osz, osz == 1 ? 0xC6 : 0xC7, 1, 0, -1, &m, 0);
    imm_osz(j, osz == 8 ? 4 : osz, v);
}
static void mov_ri(jc *j, int r, uint32_t v)
{
    if (r & 8) eb(j, 0x41);
    eb(j, 0xB8u + (unsigned)(r & 7));
    e32(j, v);
}
static void mov_ri64(jc *j, int r, uint64_t v)
{
    eb(j, 0x48u | (r & 8 ? 1u : 0u));
    eb(j, 0xB8u + (unsigned)(r & 7));
    e64(j, v);
}
/* movzx/movsx r32, r/m of ssz (1 or 2) bytes */
static void movzx_rr(jc *j, int d, int s, int ssz) { O(j, 4, ssz == 1 ? 0x0FB6 : 0x0FB7, 2, d, s, NULL, ssz == 1 ? F_BM : 0); }
static void movzx_rm(jc *j, int d, mop m, int ssz) { O(j, 4, ssz == 1 ? 0x0FB6 : 0x0FB7, 2, d, -1, &m, 0); }
static void movsx_rr(jc *j, int d, int s, int ssz) { O(j, 4, ssz == 1 ? 0x0FBE : 0x0FBF, 2, d, s, NULL, ssz == 1 ? F_BM : 0); }
static void lea(jc *j, int osz, int d, mop m) { O(j, osz, 0x8D, 1, d, -1, &m, 0); }

/* aop: 0 add 1 or 2 adc 3 sbb 4 and 5 sub 6 xor 7 cmp */
static void alu_rr(jc *j, int osz, unsigned aop, int d, int s)
{
    O(j, osz, aop * 8 + (osz == 1 ? 0u : 1u), 1, s, d, NULL, bf(osz));
}
static void alu_rm(jc *j, int osz, unsigned aop, int d, mop m)
{
    O(j, osz, aop * 8 + (osz == 1 ? 2u : 3u), 1, d, -1, &m, bf(osz));
}
static void alu_ri(jc *j, int osz, unsigned aop, int d, uint32_t v)
{
    if (osz == 1) { O(j, 1, 0x80, 1, (int)aop, d, NULL, F_BM); eb(j, v & 0xFF); }
    else if (fits8(osz, v)) { O(j, osz, 0x83, 1, (int)aop, d, NULL, 0); eb(j, v & 0xFF); }
    else { O(j, osz, 0x81, 1, (int)aop, d, NULL, 0); imm_osz(j, osz == 8 ? 4 : osz, v); }
}
static void alu_mi(jc *j, int osz, unsigned aop, mop m, uint32_t v)
{
    if (osz == 1) { O(j, 1, 0x80, 1, (int)aop, -1, &m, 0); eb(j, v & 0xFF); }
    else if (fits8(osz, v)) { O(j, osz, 0x83, 1, (int)aop, -1, &m, 0); eb(j, v & 0xFF); }
    else { O(j, osz, 0x81, 1, (int)aop, -1, &m, 0); imm_osz(j, osz == 8 ? 4 : osz, v); }
}
static void test_rr(jc *j, int osz, int a, int b) { O(j, osz, osz == 1 ? 0x84 : 0x85, 1, b, a, NULL, bf(osz)); }
/* group 3 / 4 / 5 single operand: digit 0 inc 1 dec (FE/FF), 2 not 3 neg (F6/F7) */
static void unary_r(jc *j, int osz, int digit, int r)
{
    unsigned opc = digit < 2 ? (osz == 1 ? 0xFE : 0xFF) : (osz == 1 ? 0xF6 : 0xF7);
    O(j, osz, opc, 1, digit, r, NULL, osz == 1 ? F_BM : 0);
}
/* kind: 0 rol 1 ror 4 shl 5 shr 7 sar */
static void shift_ri(jc *j, int osz, unsigned kind, int r, unsigned cnt)
{
    if (cnt == 1) { O(j, osz, osz == 1 ? 0xD0 : 0xD1, 1, (int)kind, r, NULL, osz == 1 ? F_BM : 0); return; }
    O(j, osz, osz == 1 ? 0xC0 : 0xC1, 1, (int)kind, r, NULL, osz == 1 ? F_BM : 0);
    eb(j, cnt & 0xFF);
}
static void shift_rcl(jc *j, int osz, unsigned kind, int r)
{
    O(j, osz, osz == 1 ? 0xD2 : 0xD3, 1, (int)kind, r, NULL, osz == 1 ? F_BM : 0);
}
static void imul_rr(jc *j, int osz, int d, int s) { O(j, osz, 0x0FAF, 2, d, s, NULL, 0); }
static void imul_rri(jc *j, int osz, int d, int s, uint32_t v)
{
    if (fits8(osz, v)) { O(j, osz, 0x6B, 1, d, s, NULL, 0); eb(j, v & 0xFF); }
    else { O(j, osz, 0x69, 1, d, s, NULL, 0); imm_osz(j, osz, v); }
}
static void setcc_r(jc *j, unsigned cc, int r) { O(j, 4, 0x0F90u + cc, 2, 0, r, NULL, F_BM); }
static void cmov_rr(jc *j, int osz, unsigned cc, int d, int s) { O(j, osz, 0x0F40u + cc, 2, d, s, NULL, 0); }
static void bt_mi(jc *j, mop m, unsigned bit) { O(j, 4, 0x0FBA, 2, 4, -1, &m, 0); eb(j, bit); }
static void jmp_r(jc *j, int r) { O(j, 4, 0xFF, 1, 4, r, NULL, 0); }
static void jmp_m(jc *j, mop m) { O(j, 4, 0xFF, 1, 4, -1, &m, 0); }
static void call_m(jc *j, mop m) { O(j, 4, 0xFF, 1, 2, -1, &m, 0); }

/* ---- labels and jumps ---------------------------------------------------- */

static int lab_new(jc *j)
{
    if (j->nlab >= MAXL) { j->toomany = 1; return 0; }
    j->lab[j->nlab] = -1;
    return j->nlab++;
}
static void lab_bind(jc *j, int l) { j->lab[l] = pos(j); }
/* a rel32 field (the last field of its instruction) aimed at label l */
static void rel_lab(jc *j, int l)
{
    if (j->nfix >= MAXF) j->toomany = 1;
    else { j->fix[j->nfix].at = pos(j); j->fix[j->nfix].lab = l; j->nfix++; }
    e32(j, 0);
}
static void rel_abs(jc *j, const uint8_t *t)
{
    e32(j, (uint32_t)(int32_t)(t - (j->p + 4)));
}
static void jcc_l(jc *j, unsigned cc, int l) { eb(j, 0x0F); eb(j, 0x80u + cc); rel_lab(j, l); }
static void jmp_l(jc *j, int l) { eb(j, 0xE9); rel_lab(j, l); }
static void jcc_a(jc *j, unsigned cc, const uint8_t *t) { eb(j, 0x0F); eb(j, 0x80u + cc); rel_abs(j, t); }
static void jmp_a(jc *j, const uint8_t *t) { eb(j, 0xE9); rel_abs(j, t); }
/* Jumps to a shared routine that returns by jmp rbp. A real call would
 * move rsp, and the Windows unwind data describes one fixed frame. */
static void call_cont(jc *j, const uint8_t *routine)
{
    eb(j, 0x48); eb(j, 0x8D); eb(j, 0x2D); e32(j, 5);   /* lea rbp, [rip + 5] */
    jmp_a(j, routine);
}

static stub *stub_new(jc *j, int type)
{
    stub *s;
    if (j->nstub >= MAXS) { j->toomany = 1; return &j->st[0]; }
    s = &j->st[j->nstub++];
    memset(s, 0, sizeof *s);
    s->type = type;
    s->lab = lab_new(j);
    return s;
}

/* ---- guest state helpers ------------------------------------------------- */

/* n more guest instructions have retired. r12 counts down to the point
 * where host code must stop (see the head of each block). */
static void retire(jc *j, uint32_t n) { alu_ri(j, 8, 5, R12, n); }

static void spill(jc *j)
{
    int i;
    for (i = 0; i < 8; i++) mov_mr(j, 4, CPU(O_R(i)), G[i]);
}
static void reload(jc *j)
{
    int i;
    for (i = 0; i < 8; i++) mov_rm(j, 4, G[i], CPU(O_R(i)));
}

/* Guest register g of size sz (0 1 2) into host t (rax rcx rdx),
 * zero-extended. Leaves the host flags alone. */
static void ld_greg(jc *j, int t, int g, unsigned sz)
{
    if (sz == 2) mov_rr(j, 4, t, G[g]);
    else if (sz == 1) movzx_rr(j, t, G[g], 2);
    else if (g < 4) movzx_rr(j, t, G[g], 1);
    else {   /* ah ch dh bh */
        mov_rr(j, 4, t, G[g - 4]);
        O(j, 4, 0x0FB6, 2, t, t + 4, NULL, F_NOREX);   /* movzx t, t-high */
    }
}
/* The low sz bytes of host t (rax rcx rdx) into guest register g; tmp (one
 * of rax rcx rdx, not t) is used for ah..bh. Leaves the host flags alone. */
static void st_greg(jc *j, int g, int t, unsigned sz, int tmp)
{
    if (sz == 2) mov_rr(j, 4, G[g], t);
    else if (sz == 1) mov_rr(j, 2, G[g], t);
    else if (g < 4) mov_rr(j, 1, G[g], t);
    else {
        mov_rr(j, 4, tmp, G[g - 4]);
        O(j, 1, 0x88, 1, t, tmp + 4, NULL, F_NOREX);   /* mov tmp-high, t-low */
        mov_rr(j, 4, G[g - 4], tmp);
    }
}
static void ld_mem(jc *j, int t, unsigned sz, int areg)
{
    if (sz == 2) mov_rm(j, 4, t, GMEM(areg));
    else movzx_rm(j, t, GMEM(areg), sz == 1 ? 2 : 1);
}
static void st_mem(jc *j, int t, unsigned sz, int areg) { mov_mr(j, SZB(sz), GMEM(areg), t); }

static void clobber(jc *j) { j->hf_cf = j->hf_rest = 0; }

/* ---- flags --------------------------------------------------------------- */

/* Sets the host's status flags from the lazy state for cc_op `op`.
 * Uses rax and rcx. */
static void emit_mat(jc *j, unsigned op)
{
    unsigned kind = op & ~3u, s = op & 3u;
    int osz = s == 0 ? 1 : s == 1 ? 2 : 4;
    if (op == B32_CC_EAGER || s == 3 || kind > B32_CC_HOST || kind == B32_CC_HOST || kind == 0) {
        /* an EFLAGS image: OF through the add trick, the rest with sahf */
        mov_rm(j, 4, RAX, CPU(kind == B32_CC_HOST && s != 3 ? OFF(cc_res) : OFF(eflags)));
        mov_rr(j, 4, RCX, RAX);
        shift_ri(j, 4, 4, RAX, 8);       /* ah = SF ZF - AF - PF - CF  */
        shift_ri(j, 4, 5, RCX, 11);
        alu_ri(j, 4, 4, RCX, 1);         /* ecx = OF                   */
        alu_ri(j, 1, 0, RCX, 0x7F);      /* add cl, 7Fh: OF = ecx      */
        eb(j, 0x9E);                     /* sahf                       */
        return;
    }
    switch (kind) {
    case B32_CC_LOGIC:
        mov_rm(j, 4, RAX, CPU(OFF(cc_res)));
        test_rr(j, osz, RAX, RAX);
        return;
    case B32_CC_ADD: case B32_CC_SUB:
        mov_rm(j, 4, RAX, CPU(OFF(cc_a)));
        alu_rm(j, osz, kind == B32_CC_ADD ? 0u : 7u, RAX, CPU(OFF(cc_b)));
        return;
    case B32_CC_ADC: case B32_CC_SBB:
        mov_rm(j, 4, RAX, CPU(OFF(cc_a)));
        bt_mi(j, CPU(OFF(cc_cf)), 0);
        alu_rm(j, osz, kind == B32_CC_ADC ? 2u : 3u, RAX, CPU(OFF(cc_b)));
        return;
    default:   /* INC, DEC */
        mov_rm(j, 4, RAX, CPU(OFF(cc_a)));
        bt_mi(j, CPU(OFF(cc_cf)), 0);
        unary_r(j, osz, kind == B32_CC_INC ? 0 : 1, RAX);
        return;
    }
}

static void ev(jc *j, int e)
{
    if (j->pass == 1 && j->cur >= 0 && j->cur < MAXI) {
        if (!j->ev_first[j->cur]) j->ev_first[j->cur] = (uint8_t)e;
        j->ev_last[j->cur] = (uint8_t)e;
    }
}
/* this record's lazy-flag stores are dead */
static int elide(const jc *j) { return j->pass == 2 && j->cur >= 0 && j->cur < MAXI && j->dead[j->cur]; }

static void need_flags(jc *j, int cf, int rest)
{
    if ((!cf || j->hf_cf) && (!rest || j->hf_rest)) return;
    ev(j, EV_O);
    if (j->sk >= 0) emit_mat(j, (unsigned)j->sk);
    else call_cont(j, j->J->mat_dyn);
    j->hf_cf = j->hf_rest = 1;
}
static void need_cc(jc *j, unsigned cc)
{
    unsigned k = cc >> 1;
    need_flags(j, k == 1 || k == 3, k != 1);
}

/* Records a result: cc_res from host register r and cc_op = k. The host
 * flags are then the guest's. */
static void cc_store(jc *j, unsigned k, int r)
{
    ev(j, EV_W);
    j->hf_cf = j->hf_rest = 1;
    if (elide(j)) { j->sk = -1; return; }
    mov_mr(j, 4, CPU(OFF(cc_res)), r);
    mov_mi(j, 4, CPU(OFF(cc_op)), k);
    j->sk = (int)k;
}
/* cc_res = the host's EFLAGS, cc_op = HOST (after a native shift or
 * multiply whose flags have no lazy form). Uses rcx. */
static void cc_store_host(jc *j)
{
    ev(j, EV_W);
    if (elide(j)) { j->hf_cf = j->hf_rest = 1; j->sk = -1; return; }
    eb(j, 0x9C);         /* pushfq  */
    eb(j, 0x59);         /* pop rcx */
    mov_mr(j, 4, CPU(OFF(cc_res)), RCX);
    mov_mi(j, 4, CPU(OFF(cc_op)), B32_CC_HOST);
    j->hf_cf = j->hf_rest = 1;
    j->sk = -1;   /* the handler would leave EAGER; either is read at run time */
}
/* cc_cf = the guest's CF, which the host's CF holds now */
static void save_cf(jc *j)
{
    setcc_r(j, 2, RBP);
    movzx_rr(j, RBP, RBP, 1);
    mov_mr(j, 4, CPU(OFF(cc_cf)), RBP);
}

/* ---- memory -------------------------------------------------------------- */

static int slow_label(jc *j)
{
    ev(j, EV_O);
    if (j->slow < 0) {
        stub *s = stub_new(j, j->term ? ST_SLOW_EXIT : ST_SLOW);
        s->i = j->cur;
        s->fpend = j->fpend;
        if (!j->term) s->back = lab_new(j);
        j->slow = (int)(s - j->st);
    }
    return j->st[j->slow].lab;
}

enum { GR, GW, GRW };

/* A host instruction at `at` reads or writes guest memory through the
 * guest view: a fault there continues at this record's slow path. */
static void trap_site(jc *j, int at)
{
    int slow = slow_label(j);
    if (j->nsite >= MAXT) { j->toomany = 1; return; }
    j->site[j->nsite].at = at;
    j->site[j->nsite].lab = slow;
    j->nsite++;
}

/* Announces an access of n bytes at the guest address in host register a.
 *
 * With fast memory this emits nothing: the access itself is the test (see
 * trap_site). The caller must then make every such access of the record
 * before it changes any guest state. A misaligned 16-byte SSE operand that
 * must be aligned (which the host also requires) still takes the slow path
 * through a test here.
 *
 * Otherwise it is the interpreter's fast-path test, which jumps to the
 * slow path when it fails. Uses rax and the host flags. */
static void guard_x(jc *j, int a, int n, int mode, int aligned);
static void guard(jc *j, int a, int n, int mode) { guard_x(j, a, n, mode, 0); }

/* For records that change guest state before their access: makes sure now
 * that the access will not fault. With fast memory it touches the first
 * and last byte (a write puts back what it read); uses rax, not the flags. */
static void guard_now(jc *j, int a, int n, int mode)
{
    int k;
    if (!j->fast) { guard_x(j, a, n, mode, 0); return; }
    slow_label(j);
    for (k = 0; k < 2; k++) {
        mop m = MX(a, R13, 0, k ? n - 1 : 0);
        if (k && n == 1) break;
        O(j, 4, 0x0FB6, 2, RAX, -1, &m, 0);                    /* movzx eax, byte [m] */
        if (mode != GR) O(j, 1, 0x88, 1, RAX, -1, &m, F_BR);   /* mov [m], al */
    }
}

static void guard_x(jc *j, int a, int n, int mode, int aligned)
{
    int slow = slow_label(j);
    if (j->fast) {
        if (aligned) {
            O(j, 1, 0xF6, 1, 0, a, NULL, F_BM);  /* test a-low, n-1 */
            eb(j, (unsigned)(n - 1));
            jcc_l(j, 5, slow);
            clobber(j);
        }
        return;
    }
    mov_rr(j, 4, RAX, a);
    shift_ri(j, 4, 5, RAX, 12);
    if (mode == GR) {
        mop m = M(RAX, 0);
        alu_rm(j, 8, 0, RAX, CPU(OFF(pflags)));
        O(j, 1, 0xF6, 1, 0, -1, &m, 0);      /* test byte [pflags+rax], R */
        eb(j, B32_PF_R);
        jcc_l(j, 4, slow);                   /* jz */
    } else {
        unsigned msk = mode == GW ? B32_PF_W | B32_PF_CODE : B32_PF_R | B32_PF_W | B32_PF_CODE;
        unsigned want = mode == GW ? B32_PF_W : B32_PF_R | B32_PF_W;
        alu_rm(j, 8, 0, RAX, CPU(OFF(pflags)));
        movzx_rm(j, RAX, M(RAX, 0), 1);
        alu_ri(j, 4, 4, RAX, msk);
        alu_ri(j, 4, 7, RAX, want);
        jcc_l(j, 5, slow);                   /* jne */
    }
    if (aligned) {
        O(j, 1, 0xF6, 1, 0, a, NULL, F_BM);  /* test a-low, n-1 */
        eb(j, (unsigned)(n - 1));
        jcc_l(j, 5, slow);
    } else if (n > 1) {
        /* aligned accesses cannot cross a page; others are checked aside */
        stub *s = stub_new(j, ST_XCHK);
        s->areg = a;
        s->nbytes = n;
        s->slow = slow;
        s->back = lab_new(j);
        O(j, 1, 0xF6, 1, 0, a, NULL, F_BM);  /* test a-low, n-1 */
        eb(j, (unsigned)(n - 1));
        jcc_l(j, 5, s->lab);
        lab_bind(j, s->back);
    }
    clobber(j);
}

/* The memory operand's guest address into edx. 0 for forms left to the
 * handler (16-bit addressing). Segment bases are folded in as constants; a
 * change to one flushes translated code. */
static int ea(jc *j, const b32_insn *in)
{
    uint32_t d = in->disp + j->c->seg_base[in->seg];
    if (in->asz16) return 0;
    if (in->base == B32_NOREG && in->index == B32_NOREG) mov_ri(j, RDX, d);
    else lea(j, 4, RDX, MX(in->base == B32_NOREG ? -1 : G[in->base],
                           in->index == B32_NOREG ? -1 : G[in->index], in->scale, (int32_t)d));
    return 1;
}

static int ss_flat(const jc *j) { return j->c->seg_base[B32_SS] == 0; }

/* ---- integer instructions ------------------------------------------------ */

enum { K_REG, K_MEM, K_IMM };
typedef struct { int k; int r; uint32_t v; } opd;

static opd o_reg(int r) { opd o; o.k = K_REG; o.r = r; o.v = 0; return o; }
static opd o_mem(void) { opd o; o.k = K_MEM; o.r = 0; o.v = 0; return o; }
static opd o_imm(uint32_t v) { opd o; o.k = K_IMM; o.r = 0; o.v = v; return o; }

static void ld_opd(jc *j, int t, opd o, unsigned sz)
{
    if (o.k == K_REG) ld_greg(j, t, o.r, sz);
    else if (o.k == K_MEM) ld_mem(j, t, sz, RDX);
    else mov_ri(j, t, o.v & MASK(sz));
}
static void st_opd(jc *j, opd o, int t, unsigned sz, int tmp)
{
    if (o.k == K_REG) st_greg(j, o.r, t, sz, tmp);
    else st_mem(j, t, sz, RDX);
}

/* A read-modify-write of the memory operand, whose old value is in rax:
 * with fast memory, a store of that value finds out now whether the
 * record's store can fault, before any flag state changes. */
static void rmw_probe(jc *j, opd d, unsigned sz)
{
    if (j->fast && d.k == K_MEM) st_mem(j, RAX, sz, RDX);
}

static unsigned alu_kind(unsigned aop)
{
    switch (aop) {
    case 0: return B32_CC_ADD;
    case 2: return B32_CC_ADC;
    case 3: return B32_CC_SBB;
    case 5: case 7: return B32_CC_SUB;
    default: return B32_CC_LOGIC;
    }
}

static void emit_alu(jc *j, unsigned aop, unsigned sz, opd d, opd s)
{
    int osz = SZB(sz);
    unsigned kind = alu_kind(aop), k = kind | sz, hop = aop == 7 ? 5 : aop;
    int arith = kind != B32_CC_LOGIC;
    uint32_t iv = s.v & MASK(sz);

    if (aop == 2 || aop == 3) { need_flags(j, 1, 0); save_cf(j); }
    if (sz == 2 && d.k == K_REG && s.k != K_MEM && aop != 7) {
        int h = G[d.r];
        if (arith && !elide(j)) {
            mov_mr(j, 4, CPU(OFF(cc_a)), h);
            if (s.k == K_REG) mov_mr(j, 4, CPU(OFF(cc_b)), G[s.r]);
            else mov_mi(j, 4, CPU(OFF(cc_b)), iv);
        }
        if (s.k == K_REG) alu_rr(j, 4, hop, h, G[s.r]);
        else alu_ri(j, 4, hop, h, iv);
        cc_store(j, k, h);
        return;
    }
    ld_opd(j, RAX, d, sz);
    if (aop != 7) rmw_probe(j, d, sz);
    if (s.k != K_IMM) ld_opd(j, RCX, s, sz);
    if (arith && !elide(j)) {
        mov_mr(j, 4, CPU(OFF(cc_a)), RAX);
        if (s.k == K_IMM) mov_mi(j, 4, CPU(OFF(cc_b)), iv);
        else mov_mr(j, 4, CPU(OFF(cc_b)), RCX);
    }
    if (s.k == K_IMM) alu_ri(j, osz, hop, RAX, iv);
    else alu_rr(j, osz, hop, RAX, RCX);
    cc_store(j, k, RAX);
    if (aop != 7) st_opd(j, d, RAX, sz, RCX);
}

static void emit_test(jc *j, unsigned sz, opd d, opd s)
{
    int osz = SZB(sz);
    ld_opd(j, RAX, d, sz);
    if (s.k == K_IMM) alu_ri(j, osz, 4, RAX, s.v & MASK(sz));
    else { ld_opd(j, RCX, s, sz); alu_rr(j, osz, 4, RAX, RCX); }
    cc_store(j, B32_CC_LOGIC | sz, RAX);
}

static void emit_incdec(jc *j, int dec, unsigned sz, opd d)
{
    int osz = SZB(sz), cf_ok;
    unsigned prev = j->sk >= 0 ? (unsigned)j->sk & ~3u : 0;
    ev(j, EV_O);   /* keeps CF from the lazy state */
    if (j->sk >= 0 && (prev == B32_CC_INC || prev == B32_CC_DEC)) {
        cf_ok = j->hf_cf;                       /* cc_cf already holds CF */
    } else if (j->sk >= 0 && prev == B32_CC_LOGIC) {
        mov_mi(j, 4, CPU(OFF(cc_cf)), 0);       /* logic ops clear CF */
        cf_ok = j->hf_cf;
    } else {
        need_flags(j, 1, 0);
        save_cf(j);
        cf_ok = 1;
    }
    if (sz == 2 && d.k == K_REG) {
        int h = G[d.r];
        mov_mr(j, 4, CPU(OFF(cc_a)), h);
        unary_r(j, 4, dec, h);
        cc_store(j, (dec ? B32_CC_DEC : B32_CC_INC) | sz, h);
    } else {
        ld_opd(j, RAX, d, sz);
        mov_mr(j, 4, CPU(OFF(cc_a)), RAX);
        unary_r(j, osz, dec, RAX);
        cc_store(j, (dec ? B32_CC_DEC : B32_CC_INC) | sz, RAX);
        st_opd(j, d, RAX, sz, RCX);
    }
    j->hf_cf = cf_ok;   /* inc and dec keep CF */
}

static void emit_negnot(jc *j, int neg, unsigned sz, opd d)
{
    int osz = SZB(sz);
    if (!neg && sz == 2 && d.k == K_REG) { unary_r(j, 4, 2, G[d.r]); return; }
    ld_opd(j, RAX, d, sz);
    rmw_probe(j, d, sz);
    if (neg) {
        if (!elide(j)) {
            mov_mi(j, 4, CPU(OFF(cc_a)), 0);
            mov_mr(j, 4, CPU(OFF(cc_b)), RAX);
        }
        unary_r(j, osz, 3, RAX);
        cc_store(j, B32_CC_SUB | sz, RAX);
    } else {
        unary_r(j, osz, 2, RAX);
    }
    st_opd(j, d, RAX, sz, RCX);
}

/* shl shr sar rol ror (kinds 0 1 4 5 6 7) */
static void emit_shift(jc *j, const b32_insn *in, unsigned sz, opd d)
{
    int osz = SZB(sz);
    unsigned kind = in->op == 6 ? 4u : in->op, cnt = in->imm & 31u;
    if (!in->imm2 && cnt == 0) return;      /* nothing changes */
    /* a zero count keeps all flags, and rotates keep SF ZF AF PF */
    if (in->imm2 || kind < 2) need_flags(j, 1, 1);
    ld_opd(j, RAX, d, sz);
    rmw_probe(j, d, sz);
    if (in->imm2) { mov_rr(j, 4, RCX, G[B32_ECX]); shift_rcl(j, osz, kind, RAX); }
    else shift_ri(j, osz, kind, RAX, cnt);
    cc_store_host(j);
    st_opd(j, d, RAX, sz, RCX);
}

static void emit_imul(jc *j, const b32_insn *in, unsigned sz, opd src)
{
    int osz = SZB(sz);
    ld_opd(j, RAX, src, sz);
    if (in->op == 0) { ld_greg(j, RCX, in->reg, sz); imul_rr(j, osz, RAX, RCX); }
    else imul_rri(j, osz, RAX, RAX, in->imm & MASK(sz));
    cc_store_host(j);
    st_greg(j, in->reg, RAX, sz, RCX);
}

/* 32-bit mul, imul, div, idiv of edx:eax by the operand (op 4..7). A
 * division that would fault takes the handler, which raises #DE; nothing
 * is written before the checks. div leaves the flags alone, as the
 * handler does; mul and imul take the host's. */
static void emit_muldiv(jc *j, unsigned op, opd src)
{
    int eax = G[B32_EAX], edx = G[B32_EDX];
    ld_opd(j, RCX, src, 2);
    if (op < 6) {
        mov_rr(j, 4, RAX, eax);
        unary_r(j, 4, (int)op, RCX);                  /* mul / imul ecx */
        cc_store_host(j);
        mov_rr(j, 4, eax, RAX);
        mov_rr(j, 4, edx, RDX);
        return;
    }
    test_rr(j, 4, RCX, RCX);
    jcc_l(j, 4, slow_label(j));                       /* divide by zero */
    if (op == 6) {
        alu_rr(j, 4, 7, edx, RCX);
        jcc_l(j, 3, slow_label(j));                   /* jae: quotient too big */
        mov_rr(j, 4, RAX, eax);
        mov_rr(j, 4, RDX, edx);
        unary_r(j, 4, 6, RCX);                        /* div ecx */
    } else {
        /* a 64-bit idiv cannot overflow once -1 is ruled out; then the
         * quotient must fit in 32 bits */
        alu_ri(j, 4, 7, RCX, 0xFFFFFFFFu);
        jcc_l(j, 4, slow_label(j));
        mov_rr(j, 4, RAX, edx);
        shift_ri(j, 8, 4, RAX, 32);
        mov_rr(j, 4, RDX, eax);
        alu_rr(j, 8, 1, RAX, RDX);                    /* rax = edx:eax */
        eb(j, 0x48); eb(j, 0x99);                     /* cqo */
        O(j, 8, 0x63, 1, RCX, RCX, NULL, 0);          /* movsxd rcx, ecx */
        unary_r(j, 8, 7, RCX);                        /* idiv rcx */
        O(j, 8, 0x63, 1, RBP, RAX, NULL, 0);          /* movsxd rbp, eax */
        alu_rr(j, 8, 7, RBP, RAX);
        jcc_l(j, 5, slow_label(j));                   /* quotient too big */
    }
    mov_rr(j, 4, eax, RAX);
    mov_rr(j, 4, edx, RDX);
    clobber(j);
}

/* mov to an operand from host register t (rax rcx) */
static void emit_mov_to(jc *j, opd d, int t, unsigned sz)
{
    st_opd(j, d, t, sz, t == RAX ? RCX : RAX);
}

static void emit_mov_imm(jc *j, opd d, uint32_t v, unsigned sz)
{
    if (d.k == K_MEM) { mov_mi(j, SZB(sz), GMEM(RDX), v); return; }
    if (sz == 2) mov_ri(j, G[d.r], v);
    else if (sz == 1) { O(j, 2, 0xC7, 1, 0, G[d.r], NULL, 0); e16(j, v & 0xFFFF); }
    else if (d.r < 4) { O(j, 1, 0xC6, 1, 0, G[d.r], NULL, F_BM); eb(j, v & 0xFF); }
    else { mov_ri(j, RAX, v); st_greg(j, d.r, RAX, 0, RCX); }
}

/* mov d, s where one side is a register */
static void emit_mov(jc *j, opd d, opd s, unsigned sz)
{
    if (sz != 0 && d.k == K_REG && s.k == K_REG) { mov_rr(j, SZB(sz), G[d.r], G[s.r]); return; }
    if (sz != 0 && d.k == K_REG && s.k == K_MEM) { mov_rm(j, SZB(sz), G[d.r], GMEM(RDX)); return; }
    if (d.k == K_MEM && s.k == K_REG && (sz != 0 || s.r < 4)) { mov_mr(j, SZB(sz), GMEM(RDX), G[s.r]); return; }
    if (sz == 0 && d.k == K_REG && d.r < 4 && s.k == K_MEM) { mov_rm(j, 1, G[d.r], GMEM(RDX)); return; }
    ld_opd(j, RAX, s, sz);
    emit_mov_to(j, d, RAX, sz);
}

static void push_addr(jc *j)
{
    lea(j, 4, RDX, M(RSI, -4));
    guard(j, RDX, 4, GW);
}

/* ---- SSE ------------------------------------------------------------------ */

#define XM(i) CPU(OFF(xmm) + 16 * (int32_t)((i) & 7))

/* [pfx] 0F op with an xmm (or GPR) reg field; w: REX.W */
static void sse(jc *j, unsigned pfx, unsigned op, int reg, int rmr, const mop *m, int w)
{
    j->istart = pos(j);
    if (pfx) eb(j, pfx);
    O(j, w ? 8 : 4, 0x0F00u | op, 2, reg, rmr, m, 0);
}
static void movups_ld(jc *j, int x, mop m) { sse(j, 0, 0x10, x, -1, &m, 0); }
static void movups_st(jc *j, mop m, int x) { sse(j, 0, 0x11, x, -1, &m, 0); }

/* Floating-point SSE runs inline only while the host's MXCSR holds the
 * guest's, which mx_load arranges when the guest masks every exception
 * (otherwise the handler must produce the exact fault). */
static void need_mx(jc *j)
{
    stub *s;
    if (j->mxk) return;
    j->mxk = 1;
    s = stub_new(j, ST_MX);
    s->slow = slow_label(j);
    s->back = lab_new(j);
    alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
    jcc_l(j, 4, s->lab);                      /* je: not loaded */
    lab_bind(j, s->back);
    clobber(j);
}

/* The source operand: guest memory at rdx (n bytes), or for a register
 * xmm1, loaded here (the b32_cpu's xmm array is not 16-byte aligned, and
 * SSE memory operands must be). Returns 1 for xmm1. */
static int sse_src(jc *j, const b32_insn *in, int n, int al)
{
    if (!in->mem) { movups_ld(j, 1, XM(in->rm)); return 1; }
    guard_x(j, RDX, n, GR, al && n == 16);
    return 0;
}
/* [pfx] 0F op reg, source as sse_src left it */
static void sse_s(jc *j, unsigned pfx, unsigned op, int reg, int x1)
{
    mop m = GMEM(RDX);
    if (x1) sse(j, pfx, op, reg, 1, NULL, 0);
    else sse(j, pfx, op, reg, -1, &m, 0);
}

static int emit_sse(jc *j, const b32_insn *in)
{
    unsigned f = in->imm2, op = in->opcode;
    int dbl = (f & V_DBL) != 0, scal = (f & V_SCAL) != 0, al = (f & V_AL) != 0;
    int src;

    if (!(f & V_X) || (f & (V_SRCMM | V_DSTMM))) return 0;
    if (in->mem && in->asz16) return 0;

    if (in->fn == b32_h_farith) {
        unsigned pfx = scal ? (dbl ? 0xF2 : 0xF3) : (dbl ? 0x66 : 0);
        if (in->op > F_SQRT || j->c->soft_fp) return 0;
        if (in->mem) ea(j, in);
        src = sse_src(j, in, scal ? (dbl ? 8 : 4) : 16, al);
        need_mx(j);
        movups_ld(j, 0, XM(in->reg));
        sse_s(j, pfx, op, 0, src);
        movups_st(j, XM(in->reg), 0);
        return 1;
    }
    if (in->fn == b32_h_pint) {
        static const uint8_t hop[4] = { 0xDB, 0xDF, 0xEB, 0xEF };   /* pand pandn por pxor */
        if (in->op < P_AND || in->op > P_XOR) return 0;
        if (!in->mem && in->rm == in->reg && (in->op == P_XOR || in->op == P_ANDN)) {
            alu_rr(j, 4, 6, RAX, RAX);               /* xorps x, x: zero */
            mov_mr(j, 8, XM(in->reg), RAX);
            mov_mr(j, 8, CPU(OFF(xmm) + 16 * (in->reg & 7) + 8), RAX);
            clobber(j);
            return 1;
        }
        if (in->mem) ea(j, in);
        src = sse_src(j, in, 16, al);
        movups_ld(j, 0, XM(in->reg));
        sse_s(j, 0x66, hop[in->op - P_AND], 0, src);
        movups_st(j, XM(in->reg), 0);
        return 1;
    }
    if (in->fn == b32_h_smov) {
        switch (in->op) {
        case M_LOAD16:
            if (in->mem) { ea(j, in); guard_x(j, RDX, 16, GR, al); movups_ld(j, 0, GMEM(RDX)); }
            else movups_ld(j, 0, XM(in->rm));
            movups_st(j, XM(in->reg), 0);
            return 1;
        case M_STORE16:
            movups_ld(j, 0, XM(in->reg));
            if (in->mem) {
                ea(j, in);
                guard_x(j, RDX, 16, GW, al);
                movups_st(j, GMEM(RDX), 0);
            } else {
                movups_st(j, XM(in->rm), 0);
            }
            return 1;
        case M_MOVSS: case M_MOVSD: {
            int w = in->op == M_MOVSD;
            if (in->mem) {
                ea(j, in);
                guard(j, RDX, w ? 8 : 4, GR);
                if (w) { mop m = GMEM(RDX); sse(j, 0xF3, 0x7E, 0, -1, &m, 0); }   /* movq xmm0, m64 */
                else { mop m = GMEM(RDX); sse(j, 0x66, 0x6E, 0, -1, &m, 0); }     /* movd xmm0, m32 */
                movups_st(j, XM(in->reg), 0);
            } else {
                mov_rm(j, w ? 8 : 4, RAX, XM(in->rm));
                mov_mr(j, w ? 8 : 4, XM(in->reg), RAX);
            }
            return 1;
        }
        case M_MOVSS_ST: case M_MOVSD_ST: {
            int w = in->op == M_MOVSD_ST;
            if (in->mem) { ea(j, in); guard(j, RDX, w ? 8 : 4, GW); }
            mov_rm(j, w ? 8 : 4, RAX, XM(in->reg));
            if (in->mem) mov_mr(j, w ? 8 : 4, GMEM(RDX), RAX);
            else mov_mr(j, w ? 8 : 4, XM(in->rm), RAX);
            return 1;
        }
        default:
            return 0;
        }
    }
    if (j->c->soft_fp) return 0;
    if (in->fn == b32_h_comis) {
        if (in->mem) ea(j, in);
        src = sse_src(j, in, dbl ? 8 : 4, 0);
        need_mx(j);
        movups_ld(j, 0, XM(in->reg));
        sse_s(j, dbl ? 0x66 : 0, in->op ? 0x2E : 0x2F, 0, src);
        cc_store_host(j);
        return 1;
    }
    if (in->fn == b32_h_cvt) {
        switch (in->op) {
        case C_SI2SS: case C_SI2SD:
            if (in->mem) { ea(j, in); guard(j, RDX, 4, GR); }
            need_mx(j);
            movups_ld(j, 0, XM(in->reg));
            if (in->mem) { mop m = GMEM(RDX); sse(j, in->op == C_SI2SS ? 0xF3 : 0xF2, 0x2A, 0, -1, &m, 0); }
            else sse(j, in->op == C_SI2SS ? 0xF3 : 0xF2, 0x2A, 0, G[in->rm], NULL, 0);
            movups_st(j, XM(in->reg), 0);
            return 1;
        case C_SS2SI: case C_SD2SI:
            if (in->mem) ea(j, in);
            src = sse_src(j, in, in->op == C_SS2SI ? 4 : 8, 0);
            need_mx(j);
            sse_s(j, in->op == C_SS2SI ? 0xF3 : 0xF2, in->imm ? 0x2C : 0x2D, RAX, src);
            mov_rr(j, 4, G[in->reg], RAX);
            return 1;
        case C_SS2SD: case C_SD2SS:
            if (in->mem) ea(j, in);
            src = sse_src(j, in, in->op == C_SS2SD ? 4 : 8, 0);
            need_mx(j);
            movups_ld(j, 0, XM(in->reg));
            sse_s(j, in->op == C_SS2SD ? 0xF3 : 0xF2, 0x5A, 0, src);
            movups_st(j, XM(in->reg), 0);
            return 1;
        default:
            return 0;
        }
    }
    return 0;
}

/* ---- x87 ------------------------------------------------------------------ */

#define O_FPU(f) (OFF(fpu) + (int32_t)offsetof(struct b32_fpu, f))

/* Stores fip and fop of record i, as the interpreter's begin() does.
 * Translated code leaves that to the last x87 record before anything can
 * look: a handler, a slow path or the block's exit. */
static void store_fip(jc *j, int i)
{
    const b32_insn *in = &j->b->insn[i];
    mov_mi(j, 4, CPU(O_FPU(fip)), in->addr);
    mov_mi(j, 2, CPU(O_FPU(fop)), in->imm2 & 0xFFFF);
}
static void flush_fip(jc *j)
{
    if (j->fpend >= 0) store_fip(j, j->fpend);
    j->fpend = -1;
}

/* x87 instructions run inline only while the host's x87 holds the guest's
 * state, which x87_load arranges when the guest masks every exception. It
 * goes back to the b32_cpu before any handler runs and when host code
 * exits. */
static void need_x87(jc *j)
{
    stub *s;
    if (j->x87k) return;
    j->x87k = 1;
    s = stub_new(j, ST_X87);
    s->slow = slow_label(j);
    s->back = lab_new(j);
    alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
    jcc_l(j, 4, s->lab);                      /* je: not loaded */
    lab_bind(j, s->back);
    clobber(j);
}

/* Runs the guest's x87 instruction itself: the same opcode and ModRM,
 * with a memory operand moved to its host address. */
static int emit_x87(jc *j, const b32_insn *in)
{
    unsigned k, n, x = (in->imm2 >> 8) & 7, mrm = in->imm2 & 0xFF;
    if (j->c->soft_fp) return 0;
    k = b32_x87_jit_class(in);
    if (!k) return 0;
    n = (k >> 8) & 0xFF;
    if (in->mem && (!(k & (B32_X87J_RD | B32_X87J_WR)) || in->asz16)) return 0;
    need_x87(j);                           /* first: loading it calls into C */
    if (in->mem) {
        ea(j, in);
        guard(j, RDX, (int)n, (k & B32_X87J_WR) ? GW : GR);
    }
    if (in->opcode == 0x9B) return 1;      /* fwait: nothing can be pending */
    if (!(k & B32_X87J_CTRL)) j->fpend = j->cur;   /* fip and fop: see flush_fip */
    if (k & B32_X87J_FLDCW) {
        /* a control word that unmasks an exception is the handler's */
        movzx_rm(j, RAX, GMEM(RDX), 2);
        alu_ri(j, 4, 4, RAX, 0x3F);
        alu_ri(j, 4, 7, RAX, 0x3F);
        jcc_l(j, 5, slow_label(j));
        clobber(j);
    }
    if (k & B32_X87J_FCMOV) need_cc(j, in->op);
    if (in->mem) { mop m = GMEM(RDX); O(j, 4, 0xD8u | x, 1, (int)(mrm >> 3) & 7, -1, &m, 0); }
    else { eb(j, 0xD8u | x); eb(j, mrm); }
    if (in->mem && !(k & B32_X87J_CTRL)) {
        /* fdp, after the access: a fault must find the old one */
        uint32_t base = j->c->seg_base[in->seg];
        if (base) { lea(j, 4, RAX, M(RDX, -(int32_t)base)); mov_mr(j, 4, CPU(O_FPU(fdp)), RAX); }
        else mov_mr(j, 4, CPU(O_FPU(fdp)), RDX);
    }
    if (k & B32_X87J_FCOMI) cc_store_host(j);
    if (k & B32_X87J_SWAX) mov_rr(j, 2, G[B32_EAX], RAX);
    return 1;
}

/* The guard for an ALU record's memory operand at edx. adc and sbb save
 * the carry before they read it, so their access is checked first. */
static void galu(jc *j, unsigned aop, int n, int mode)
{
    if (aop == 2 || aop == 3) guard_now(j, RDX, n, mode);
    else guard(j, RDX, n, mode);
}

/* Translates one non-terminating record. Returns 0, having emitted
 * nothing, when it must go to its handler. */
static int emit_insn(jc *j, const b32_insn *in)
{
    unsigned op = in->opcode, v = in->osz == 2 ? 1u : 2u, s;
    int m = in->mem;
    opd rm = m ? o_mem() : o_reg(in->rm);

    if (!in->two_byte && ((op >= 0xD8 && op <= 0xDF) || op == 0x9B))
        return emit_x87(j, in);
    if (in->two_byte) {
        if (emit_sse(j, in)) return 1;
        if (op >= 0x40 && op <= 0x4F && in->fn == T->cmovcc[v][m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(v), GR); }
            need_cc(j, in->op);
            if (m) { ld_mem(j, RAX, v, RDX); cmov_rr(j, SZB(v), in->op, G[in->reg], RAX); }
            else cmov_rr(j, SZB(v), in->op, G[in->reg], G[in->rm]);
            return 1;
        }
        if (op >= 0x90 && op <= 0x9F && in->fn == T->setcc[m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, 1, GW); }
            need_cc(j, in->op);
            if (!m && in->rm < 4) { setcc_r(j, in->op, G[in->rm]); return 1; }
            setcc_r(j, in->op, RAX);
            emit_mov_to(j, rm, RAX, 0);
            return 1;
        }
        if (op == 0xAF && in->fn == T->imul_r_rm[v][m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(v), GR); }
            emit_imul(j, in, v, rm);
            return 1;
        }
        if ((op == 0xB6 || op == 0xB7 || op == 0xBE || op == 0xBF) &&
            in->fn == ((op & 8) ? T->movsx : T->movzx)[op & 1][v][m]) {
            unsigned ss = op & 1;
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, ss ? 2 : 1, GR); }
            ld_opd(j, RAX, rm, ss);
            if (op & 8) movsx_rr(j, RAX, RAX, ss ? 2 : 1);
            st_greg(j, in->reg, RAX, v, RCX);
            return 1;
        }
        if (op >= 0xC8 && op <= 0xCF && in->fn == T->bswap && in->osz == 4) {
            if (G[in->reg] & 8) eb(j, 0x41);
            eb(j, 0x0F); eb(j, 0xC8u + (G[in->reg] & 7u));
            return 1;
        }
        if (in->fn == T->nop) return 1;
        return 0;
    }

    if (op < 0x40 && (op & 7) < 6) {           /* add or adc sbb and sub xor cmp */
        unsigned aop = op >> 3, f = op & 7;
        s = (f & 1) ? v : 0;
        if (f < 2) {
            if (in->fn != T->alu_rm_r[aop][s][m]) return 0;
            if (m) { if (!ea(j, in)) return 0; galu(j, aop, SZB(s), aop == 7 ? GR : GRW); }
            emit_alu(j, aop, s, rm, o_reg(in->reg));
        } else if (f < 4) {
            if (in->fn != T->alu_r_rm[aop][s][m]) return 0;
            if (m) { if (!ea(j, in)) return 0; galu(j, aop, SZB(s), GR); }
            emit_alu(j, aop, s, o_reg(in->reg), rm);
        } else {
            if (in->fn != T->alu_rm_i[aop][s][0]) return 0;
            emit_alu(j, aop, s, o_reg(0), o_imm(in->imm));
        }
        return 1;
    }

    switch (op) {
    case 0x80: case 0x81: case 0x82: case 0x83:
        s = op == 0x80 || op == 0x82 ? 0 : v;
        if (in->fn != T->alu_rm_i[in->reg][s][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; galu(j, in->reg, SZB(s), in->reg == 7 ? GR : GRW); }
        emit_alu(j, in->reg, s, rm, o_imm(in->imm));
        return 1;
    case 0x84: case 0x85:
        s = op & 1 ? v : 0;
        if (in->fn != T->test_rm_r[s][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GR); }
        emit_test(j, s, rm, o_reg(in->reg));
        return 1;
    case 0xA8: case 0xA9:
        s = op & 1 ? v : 0;
        if (in->fn != T->test_rm_i[s][0]) return 0;
        emit_test(j, s, o_reg(0), o_imm(in->imm));
        return 1;
    case 0xF6: case 0xF7:
        s = op & 1 ? v : 0;
        if (in->reg < 2) {
            if (in->fn != T->test_rm_i[s][m]) return 0;
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GR); }
            emit_test(j, s, rm, o_imm(in->imm));
            return 1;
        }
        if ((in->op == 2 || in->op == 3) && in->fn == T->grp3[s][m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GRW); }
            emit_negnot(j, in->op == 3, s, rm);
            return 1;
        }
        if (in->op >= 4 && s == 2 && in->fn == T->grp3[2][m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, 4, GR); }
            emit_muldiv(j, in->op, rm);
            return 1;
        }
        return 0;
    case 0xFE: case 0xFF:
        s = op & 1 ? v : 0;
        if (in->reg < 2) {
            if (in->fn != (in->reg ? T->dec_rm : T->inc_rm)[s][m]) return 0;
            /* emit_incdec saves CF before it reads the operand */
            if (m) { if (!ea(j, in)) return 0; guard_now(j, RDX, SZB(s), GRW); }
            emit_incdec(j, in->reg, s, rm);
            return 1;
        }
        if (in->reg == 6 && v == 2 && in->fn == T->push_rm[2][m] && ss_flat(j)) {
            if (m) {
                if (!ea(j, in)) return 0;
                guard(j, RDX, 4, GR);
                mov_rm(j, 4, RCX, GMEM(RDX));
            } else {
                mov_rr(j, 4, RCX, G[in->rm]);
            }
            push_addr(j);
            mov_mr(j, 4, GMEM(RDX), RCX);
            mov_rr(j, 4, RSI, RDX);
            return 1;
        }
        return 0;
    case 0x88: case 0x89:
        s = op & 1 ? v : 0;
        if (in->fn != T->mov_rm_r[s][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GW); }
        emit_mov(j, rm, o_reg(in->reg), s);
        return 1;
    case 0x8A: case 0x8B:
        s = op & 1 ? v : 0;
        if (in->fn != T->mov_r_rm[s][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GR); }
        emit_mov(j, o_reg(in->reg), rm, s);
        return 1;
    case 0xC6: case 0xC7:
        s = op & 1 ? v : 0;
        if (in->fn != T->mov_rm_i[s][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GW); }
        emit_mov_imm(j, rm, in->imm, s);
        return 1;
    case 0xA0: case 0xA1: case 0xA2: case 0xA3:
        s = op & 1 ? v : 0;
        if (in->fn != ((op & 2) ? T->mov_moffs_store : T->mov_moffs_load)[s]) return 0;
        if (!ea(j, in)) return 0;
        guard(j, RDX, SZB(s), (op & 2) ? GW : GR);
        if (op & 2) emit_mov(j, o_mem(), o_reg(0), s);
        else emit_mov(j, o_reg(0), o_mem(), s);
        return 1;
    case 0x8D:
        if (in->fn != T->lea[v] || in->asz16) return 0;
        {
            mop a = MX(in->base == B32_NOREG ? -1 : G[in->base],
                       in->index == B32_NOREG ? -1 : G[in->index], in->scale, (int32_t)in->disp);
            int d = v == 2 ? G[in->reg] : RAX;
            if (in->base == B32_NOREG && in->index == B32_NOREG) mov_ri(j, d, in->disp);
            else lea(j, 4, d, a);
            if (v == 1) mov_rr(j, 2, G[in->reg], RAX);
        }
        return 1;
    case 0x90:
        return in->fn == T->nop;
    case 0x91: case 0x92: case 0x93: case 0x94: case 0x95: case 0x96: case 0x97:
        if (in->fn != T->xchg_eax_r[v]) return 0;
        ld_greg(j, RAX, 0, v);
        ld_greg(j, RCX, in->reg, v);
        st_greg(j, 0, RCX, v, RDX);
        st_greg(j, in->reg, RAX, v, RDX);
        return 1;
    case 0x86: case 0x87:
        s = op & 1 ? v : 0;
        if (m || in->fn != T->xchg_rm_r[s][0]) return 0;
        ld_greg(j, RAX, in->rm, s);
        ld_greg(j, RCX, in->reg, s);
        st_greg(j, in->rm, RCX, s, RDX);
        st_greg(j, in->reg, RAX, s, RDX);
        return 1;
    case 0x98:
        if (in->fn != T->cbw[v]) return 0;
        if (v == 2) movsx_rr(j, G[0], G[0], 2);
        else { movsx_rr(j, RAX, G[0], 1); mov_rr(j, 2, G[0], RAX); }
        return 1;
    case 0x99:
        if (in->fn != T->cwd[v]) return 0;
        mov_rr(j, 4, RAX, G[0]);
        if (v == 1) eb(j, 0x66);
        eb(j, 0x99);                     /* cdq / cwd */
        mov_rr(j, v == 2 ? 4 : 2, G[2], RDX);
        return 1;
    case 0x50: case 0x51: case 0x52: case 0x53: case 0x54: case 0x55: case 0x56: case 0x57:
        if (v != 2 || in->fn != T->push_r[2] || !ss_flat(j)) return 0;
        push_addr(j);
        mov_mr(j, 4, GMEM(RDX), G[in->reg]);
        mov_rr(j, 4, RSI, RDX);
        return 1;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (v != 2 || in->fn != T->pop_r[2] || !ss_flat(j)) return 0;
        guard(j, RSI, 4, GR);
        mov_rm(j, 4, RAX, GMEM(RSI));
        lea(j, 4, RSI, M(RSI, 4));
        mov_rr(j, 4, G[in->reg], RAX);
        return 1;
    case 0x68: case 0x6A:
        if (v != 2 || in->fn != T->push_i[2] || !ss_flat(j)) return 0;
        push_addr(j);
        mov_mi(j, 4, GMEM(RDX), in->imm);
        mov_rr(j, 4, RSI, RDX);
        return 1;
    case 0xC9:
        if (v != 2 || in->fn != T->leave[2] || !ss_flat(j)) return 0;
        guard(j, RDI, 4, GR);
        mov_rm(j, 4, RAX, GMEM(RDI));
        lea(j, 4, RSI, M(RDI, 4));
        mov_rr(j, 4, RDI, RAX);
        return 1;
    case 0x69: case 0x6B:
        if (in->fn != T->imul_r_rm[v][m]) return 0;
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(v), GR); }
        emit_imul(j, in, v, rm);
        return 1;
    case 0xC0: case 0xC1: case 0xD0: case 0xD1: case 0xD2: case 0xD3:
        s = op & 1 ? v : 0;
        if (in->fn != T->shift[s][m] || in->op == 2 || in->op == 3) return 0;
        if (m) {
            int wr = in->imm2 || (in->imm & 31u) != 0;
            if (!ea(j, in)) return 0;
            guard(j, RDX, SZB(s), wr ? GRW : GR);
        }
        emit_shift(j, in, s, rm);
        return 1;
    case 0x40: case 0x41: case 0x42: case 0x43: case 0x44: case 0x45: case 0x46: case 0x47:
    case 0x48: case 0x49: case 0x4A: case 0x4B: case 0x4C: case 0x4D: case 0x4E: case 0x4F:
        if (in->fn != (op < 0x48 ? T->inc_r[v] : T->dec_r[v])) return 0;
        emit_incdec(j, op >= 0x48, v, o_reg(in->reg));
        return 1;
    case 0xB0: case 0xB1: case 0xB2: case 0xB3: case 0xB4: case 0xB5: case 0xB6: case 0xB7:
        if (in->fn != T->mov_r_i[0]) return 0;
        emit_mov_imm(j, o_reg(in->reg), in->imm, 0);
        return 1;
    case 0xB8: case 0xB9: case 0xBA: case 0xBB: case 0xBC: case 0xBD: case 0xBE: case 0xBF:
        if (in->fn != T->mov_r_i[v]) return 0;
        emit_mov_imm(j, o_reg(in->reg), in->imm, v);
        return 1;
    case 0xFC: case 0xFD:
        if (in->fn != (op == 0xFC ? T->cld : T->std_)) return 0;
        if (op == 0xFC) alu_mi(j, 4, 4, CPU(OFF(eflags)), ~(uint32_t)B32_FLAG_DF);
        else alu_mi(j, 4, 1, CPU(OFF(eflags)), B32_FLAG_DF);
        clobber(j);
        return 1;
    default:
        return 0;
    }
}

/* ---- block ends ---------------------------------------------------------- */

/* Leaves for a known eip. The jmp goes to the link routine until that
 * finds the target's host code and aims the jmp at it. */
static void exit_static(jc *j, uint32_t target)
{
    retire(j, j->b->real);
    if (target <= j->b->insn[j->b->n - 1].addr) {
        /* a backward jump: a stop asked for from outside (jit_limit = 0)
         * must not wait for the count to run out */
        alu_mi(j, 8, 7, CPU(OFF(jit_limit)), 0);
        mov_ri(j, RAX, target);
        jcc_a(j, 4, j->J->exit_eip);
    }
    mov_ri(j, RAX, target);
    eb(j, 0x48); eb(j, 0x8D); eb(j, 0x0D); e32(j, 1);   /* lea rcx, [rip + 1] */
    jmp_a(j, j->J->link);
}
/* Leaves for the eip in eax. */
static void exit_dyn(jc *j)
{
    retire(j, j->b->real);
    jmp_a(j, j->J->dispatch);
}

static int term_inline(const b32_cpu *c, const b32_block *b, const b32_insn *in)
{
    int flat = c->seg_base[B32_SS] == 0;
    if ((uint32_t)(in - b->insn) >= b->real) return 1;   /* the trailing goto */
    if (in->fn == T->jcc || in->fn == T->jmp) return 1;
    if (in->fn == T->call[2] || in->fn == T->ret[2]) return flat && in->osz == 4;
    if (in->fn == T->jmp_rm[2][0] || in->fn == T->jmp_rm[2][1]) return in->osz == 4 && !in->asz16;
    if (in->fn == T->call_rm[2][0] || in->fn == T->call_rm[2][1]) return flat && in->osz == 4 && !in->asz16;
    if (in->fn == T->loop) return !in->asz16;
    if (in->fn == T->hle) return in->imm < (uint32_t)c->hle_count && c->hle[in->imm].leaf;
    return 0;
}

static void call_handler(jc *j, int i);

/* A call to a leaf host function (b32_hle_entry): its handler runs from
 * host code, and the thunk's ret, when it follows, runs inline. Whatever
 * the run loop checks between blocks sends control back to it. */
static void emit_leaf_hle(jc *j, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    const uint8_t *nb = j->c->mem->base + next;
    int out = lab_new(j), dyn = lab_new(j);
    int ret_n = -1;
    if (ss_flat(j) && b32_mem_host_ptr(j->c->mem, next, 3)) {
        if (nb[0] == 0xC3) ret_n = 0;
        else if (nb[0] == 0xC2) ret_n = nb[1] | nb[2] << 8;
    }
    call_handler(j, j->cur);
    alu_mi(j, 4, 7, CPU(OFF(exit) + (int32_t)offsetof(b32_exit_info, reason)), 0);
    jcc_l(j, 5, out);
    alu_mi(j, 1, 7, CPU(OFF(flush_req)), 0);
    jcc_l(j, 5, out);
    mov_rm(j, 4, RAX, CPU(OFF(code_gen)));
    mov_rm(j, 8, RCX, CPU(OFF(mem)));
    alu_rm(j, 4, 7, RAX, M(RCX, (int32_t)offsetof(struct b32_mem, code_gen)));
    jcc_l(j, 5, out);
    mov_rm(j, 4, RAX, CPU(OFF(eip)));
    if (ret_n >= 0) {
        /* ret [n] at the address the handler returns to */
        alu_ri(j, 4, 7, RAX, next);
        jcc_l(j, 5, dyn);
        mov_rr(j, 4, RAX, RSI);
        shift_ri(j, 4, 5, RAX, 12);
        alu_rm(j, 8, 0, RAX, CPU(OFF(pflags)));
        { mop m = M(RAX, 0); O(j, 1, 0xF6, 1, 0, -1, &m, 0); eb(j, B32_PF_R); }
        jcc_l(j, 4, dyn);
        O(j, 1, 0xF6, 1, 0, RSI, NULL, F_BM);                     /* test sil, 3 */
        eb(j, 3);
        jcc_l(j, 5, dyn);
        j->notrap = 1;                                            /* tested just above */
        mov_rm(j, 4, RAX, GMEM(RSI));
        j->notrap = 0;
        lea(j, 4, RSI, M(RSI, 4 + ret_n));
        retire(j, 1);                        /* the ret */
        exit_dyn(j);
        lab_bind(j, dyn);
        mov_rm(j, 4, RAX, CPU(OFF(eip)));
    }
    exit_dyn(j);
    lab_bind(j, out);
    retire(j, j->b->real);
    mov_rm(j, 4, RAX, CPU(OFF(eip)));
    jmp_a(j, j->J->exit_eip);
}

static void emit_term(jc *j, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    ev(j, EV_O);
    flush_fip(j);
    if ((uint32_t)j->cur >= j->b->real) { exit_static(j, in->imm); return; }
    if (in->fn == T->jmp) { exit_static(j, in->imm); return; }
    if (in->fn == T->hle) { emit_leaf_hle(j, in); return; }
    if (in->fn == T->jcc) {
        int lt = lab_new(j);
        need_cc(j, in->op);
        jcc_l(j, in->op, lt);
        exit_static(j, next);
        lab_bind(j, lt);
        exit_static(j, in->imm);
        return;
    }
    if (in->fn == T->call[2]) {
        push_addr(j);
        mov_mi(j, 4, GMEM(RDX), next);
        mov_rr(j, 4, RSI, RDX);
        exit_static(j, in->imm);
        return;
    }
    if (in->fn == T->ret[2]) {
        guard(j, RSI, 4, GR);
        mov_rm(j, 4, RAX, GMEM(RSI));
        lea(j, 4, RSI, M(RSI, (int32_t)(4 + in->imm)));
        exit_dyn(j);
        return;
    }
    if (in->fn == T->jmp_rm[2][0] || in->fn == T->jmp_rm[2][1]) {
        if (in->mem) {
            ea(j, in);
            guard(j, RDX, 4, GR);
            mov_rm(j, 4, RAX, GMEM(RDX));
        } else {
            mov_rr(j, 4, RAX, G[in->rm]);
        }
        exit_dyn(j);
        return;
    }
    if (in->fn == T->call_rm[2][0] || in->fn == T->call_rm[2][1]) {
        if (in->mem) {
            ea(j, in);
            guard(j, RDX, 4, GR);
            mov_rm(j, 4, RCX, GMEM(RDX));
        } else {
            mov_rr(j, 4, RCX, G[in->rm]);
        }
        push_addr(j);
        mov_mi(j, 4, GMEM(RDX), next);
        mov_rr(j, 4, RSI, RDX);
        mov_rr(j, 4, RAX, RCX);
        exit_dyn(j);
        return;
    }
    /* loop family: 0 loopne 1 loope 2 loop 3 jecxz */
    {
        int lt = lab_new(j), lnot = lab_new(j);
        int ecx = G[B32_ECX];
        if (in->op == 3) {
            test_rr(j, 4, ecx, ecx);
            jcc_l(j, 4, lt);
        } else {
            if (in->op < 2) {
                need_flags(j, 0, 1);
                setcc_r(j, in->op == 1 ? 4u : 5u, RAX);    /* sete / setne al */
            }
            lea(j, 4, ecx, M(ecx, -1));
            test_rr(j, 4, ecx, ecx);
            if (in->op < 2) {
                jcc_l(j, 4, lnot);
                test_rr(j, 1, RAX, RAX);
            }
            jcc_l(j, 5, lt);
        }
        lab_bind(j, lnot);
        exit_static(j, next);
        lab_bind(j, lt);
        exit_static(j, in->imm);
    }
}

/* ---- block translation --------------------------------------------------- */


static void call_handler(jc *j, int i)
{
    ev(j, EV_O);
    mov_ri64(j, RAX, (uint64_t)(uintptr_t)&j->b->insn[i]);
    mov_ri64(j, RDX, (uint64_t)(uintptr_t)&j->b->insn[0]);
    call_cont(j, j->J->call_fn);
}

static void emit_stubs(jc *j)
{
    int k;
    for (k = 0; k < j->nstub; k++) {
        stub *s = &j->st[k];
        lab_bind(j, s->lab);
        switch (s->type) {
        case ST_SLOW:
            if (s->fpend >= 0) store_fip(j, s->fpend);
            call_handler(j, s->i);
            if (s->x87 || s->mx) {
                /* the handler took the guest's x87 / MXCSR back, and the
                 * rest of the block expects them on the host; when they
                 * can't go there, leave after this record */
                int bail = lab_new(j);
                if (s->x87) {
                    call_cont(j, j->J->x87_load);
                    alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
                    jcc_l(j, 4, bail);
                }
                if (s->mx) {
                    call_cont(j, j->J->mx_load);
                    alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
                    jcc_l(j, 4, bail);
                }
                if (s->remat) call_cont(j, j->J->mat_dyn);
                jmp_l(j, s->back);
                lab_bind(j, bail);
                retire(j, (uint32_t)s->i + 1);
                mov_ri(j, RAX, j->b->insn[s->i].addr + j->b->insn[s->i].len);
                jmp_a(j, j->J->exit_eip);
                break;
            }
            if (s->remat) call_cont(j, j->J->mat_dyn);
            jmp_l(j, s->back);
            break;
        case ST_SLOW_EXIT:
            if (s->fpend >= 0) store_fip(j, s->fpend);
            call_handler(j, s->i);
            mov_rm(j, 4, RAX, CPU(OFF(eip)));
            exit_dyn(j);
            break;
        case ST_XCHK:
            mov_rr(j, 4, RAX, s->areg);
            alu_ri(j, 4, 4, RAX, 0xFFF);
            alu_ri(j, 4, 7, RAX, 0x1000u - (uint32_t)s->nbytes);
            jcc_l(j, 7, s->slow);                /* ja */
            jmp_l(j, s->back);
            break;
        case ST_MX:
            call_cont(j, j->J->mx_load);
            alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
            jcc_l(j, 4, s->slow);                /* still not loaded: handler */
            jmp_l(j, s->back);
            break;
        case ST_X87:
            call_cont(j, j->J->x87_load);
            alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
            jcc_l(j, 4, s->slow);
            jmp_l(j, s->back);
            break;
        default:   /* ST_STOP */
            mov_ri(j, RAX, j->b->eip);
            jmp_a(j, j->J->exit_eip);
            break;
        }
    }
}

/* One pass over the block's records (see jc.pass). */
static void emit_body(jc *j, uint32_t jn)
{
    b32_block *b = j->b;
    uint32_t i, n = b->n;
    stub *stop;
    j->start = j->p = j->J->mem + j->J->used;
    j->end = j->J->mem + ARENA_SIZE;
    j->full = j->toomany = 0;
    j->hf_cf = j->hf_rest = 0;
    j->sk = -1;
    j->nlab = j->nfix = j->nstub = 0;
    j->nsite = 0;
    j->istart = -1;
    j->notrap = 0;
    j->fast = j->J->fast;
    j->cur = -1;
    j->x87k = j->mxk = 0;
    j->fpend = -1;

    /* stop here when the run loop wants control back */
    stop = stub_new(j, ST_STOP);
    test_rr(j, 8, R12, R12);
    jcc_l(j, 14, stop->lab);                     /* jle */

    for (i = 0; i < jn && !j->full && !j->toomany; i++) {
        const b32_insn *in = &b->insn[i];
        j->cur = (int)i;
        j->slow = -1;
        j->term = i == n - 1 && (b->real == n || i >= b->real);
        if (j->term) {
            emit_term(j, in);
        } else if (!emit_insn(j, in)) {
            flush_fip(j);
            call_handler(j, (int)i);
            clobber(j);
            j->sk = -1;
            j->x87k = j->mxk = 0;          /* call_fn took them back */
        }
        if (j->slow >= 0 && !j->term) {
            stub *s = &j->st[j->slow];
            lab_bind(j, s->back);
            s->remat = j->hf_cf || j->hf_rest;
            s->x87 = j->x87k;
            s->mx = j->mxk;
        }
    }
    j->cur = -1;
    if (jn < n) {
        flush_fip(j);
        /* the run loop executes the last record */
        retire(j, jn);
        mov_mi(j, 4, CPU(OFF(eip)), b->eip);
        mov_ri64(j, RAX, (uint64_t)(uintptr_t)&b->insn[jn]);
        jmp_a(j, j->J->exit);
    }
}

int b32_jit_compile(b32_cpu *c, b32_block *b)
{
    struct b32_jit *J = c->jit;
    jc *j;
    uint32_t i, n = b->n, jn = n;
    int k;

    b->jit_tried = 1;
    if (!J) return 0;
    if (b->real == n && !term_inline(c, b, &b->insn[n - 1])) jn = n - 1;
    if (jn == 0) return 0;

    j = J->scratch;
    j->c = c; j->J = J; j->b = b;
    memset(j->ev_first, 0, sizeof j->ev_first);
    memset(j->ev_last, 0, sizeof j->ev_last);
    memset(j->dead, 0, sizeof j->dead);
    for (j->pass = 1; j->pass <= 2; j->pass++) {
        emit_body(j, jn);
        if (j->pass == 1) {
            /* a record's stores are dead when the next record that
             * touches the lazy flags starts by overwriting them */
            for (i = 0; i < jn && i < MAXI; i++) {
                uint32_t k2;
                if (j->ev_last[i] != EV_W) continue;
                for (k2 = i + 1; k2 < jn && k2 < MAXI && !j->ev_first[k2]; k2++) {}
                j->dead[i] = k2 < jn && k2 < MAXI && j->ev_first[k2] == EV_W;
            }
        }
    }
    j->cur = -1;
    emit_stubs(j);
    if (j->full) return -1;
    if (j->toomany) return 0;
    for (k = 0; k < j->nfix; k++) {
        int at = j->fix[k].at, to = j->lab[j->fix[k].lab];
        uint32_t rel = (uint32_t)(int32_t)(to - (at + 4));
        if (to < 0) return 0;
        memcpy(j->start + at, &rel, 4);
    }
    if (j->nsite) {
        /* blocks are laid out in arena order, so the table stays sorted */
        uint32_t off = (uint32_t)(j->start - J->mem);
        if (J->ntrap + (size_t)j->nsite > J->captrap) {
            size_t cap = J->captrap ? J->captrap * 2 : 4096;
            trap_ent *t;
            while (cap < J->ntrap + (size_t)j->nsite) cap *= 2;
            t = (trap_ent *)realloc(J->trap, cap * sizeof *t);
            if (!t) return 0;
            J->trap = t;
            J->captrap = cap;
        }
        for (k = 0; k < j->nsite; k++) {
            J->trap[J->ntrap].pc = off + (uint32_t)j->site[k].at;
            J->trap[J->ntrap].to = off + (uint32_t)j->lab[j->site[k].lab];
            J->ntrap++;
        }
    }
    b->jit = j->start;
    J->used = ((size_t)(j->p - J->mem) + 15) & ~(size_t)15;
    c->stats.blocks_jitted++;
    return 1;
}

/* ---- shared routines ----------------------------------------------------- */

/* Puts the host's MXCSR back, keeping the flags guest code raised. Uses rcx. */
static void mx_sync(jc *j)
{
    int skip = lab_new(j);
    alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
    jcc_l(j, 4, skip);
    { mop m = CPU(OFF(jit_mx_tmp)); O(j, 4, 0x0FAE, 2, 3, -1, &m, 0); }    /* stmxcsr */
    mov_rm(j, 4, RCX, CPU(OFF(jit_mx_tmp)));
    alu_ri(j, 4, 4, RCX, 0x3F);
    { mop m = CPU(OFF(mxcsr)); O(j, 4, 0x09, 1, RCX, -1, &m, 0); }         /* or [mxcsr], ecx */
    { mop m = CPU(OFF(jit_host_mx)); O(j, 4, 0x0FAE, 2, 2, -1, &m, 0); }   /* ldmxcsr */
    mov_mi(j, 1, CPU(OFF(jit_mx_live)), 0);
    lab_bind(j, skip);
}

/* rax = fn(rbx, &the x87 image): a call into C with the guest registers
 * already in the b32_cpu */
static void call_img(jc *j, const void *fn)
{
    mov_rr(j, 8, ARG1, RBX);
    lea(j, 8, ARG2, CPU(OFF(jit_x87_img)));
    mov_ri64(j, RAX, (uint64_t)(uintptr_t)fn);
    O(j, 4, 0xFF, 1, 2, RAX, NULL, 0);                            /* call rax */
}

/* Takes the guest's x87 state back from the host's and gives the host its
 * control word again. The guest registers must be in the b32_cpu; uses
 * the C caller-saved registers. */
static void x87_sync(jc *j)
{
    int skip = lab_new(j);
    alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
    jcc_l(j, 4, skip);
    { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xDD, 1, 6, -1, &m, 0); }   /* fnsave */
    { mop m = CPU(OFF(jit_host_fcw)); O(j, 4, 0xD9, 1, 5, -1, &m, 0); }  /* fldcw */
    mov_mi(j, 1, CPU(OFF(jit_x87_live)), 0);
    call_img(j, (const void *)b32_x87_from_image);
    lab_bind(j, skip);
}

static void gen_shared(jc *j, struct b32_jit *J)
{
    int k, ltab, leager;
    uint8_t *mat[36];

    /* enter(c, code): the prolog the Windows unwind data describes */
    J->enter = j->p;
    eb(j, 0x53); eb(j, 0x55); eb(j, 0x56); eb(j, 0x57);          /* push rbx rbp rsi rdi */
    eb(j, 0x41); eb(j, 0x54); eb(j, 0x41); eb(j, 0x55);          /* push r12 r13 */
    eb(j, 0x41); eb(j, 0x56); eb(j, 0x41); eb(j, 0x57);          /* push r14 r15 */
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xEC); eb(j, 0x28);          /* sub rsp, 40  */
    mov_rr(j, 8, RBX, ARG1);
    mov_rr(j, 8, RAX, ARG2);
    mov_rm(j, 8, R12, CPU(OFF(jit_limit)));
    mov_mr(j, 8, CPU(OFF(jit_end)), R12);
    alu_rm(j, 8, 5, R12, CPU(O_ICOUNT));                         /* r12 = limit - count */
    mov_rm(j, 8, R13, CPU(OFF(jit_mbase)));
    reload(j);
    mov_mi(j, 1, CPU(OFF(jit_mx_live)), 0);
    mov_mi(j, 1, CPU(OFF(jit_x87_live)), 0);
    jmp_r(j, RAX);

    /* exit: rax is the return value */
    J->exit = j->p;
    j->nlab = j->nfix = 0;
    spill(j);
    mov_rm(j, 8, RCX, CPU(OFF(jit_end)));
    alu_rr(j, 8, 5, RCX, R12);
    mov_mr(j, 8, CPU(O_ICOUNT), RCX);
    mx_sync(j);
    mov_rr(j, 8, RBP, RAX);
    x87_sync(j);
    mov_rr(j, 8, RAX, RBP);
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xC4); eb(j, 0x28);          /* add rsp, 40 */
    eb(j, 0x41); eb(j, 0x5F); eb(j, 0x41); eb(j, 0x5E);          /* pop r15 r14 */
    eb(j, 0x41); eb(j, 0x5D); eb(j, 0x41); eb(j, 0x5C);          /* pop r13 r12 */
    eb(j, 0x5F); eb(j, 0x5E); eb(j, 0x5D); eb(j, 0x5B);          /* pop rdi rsi rbp rbx */
    eb(j, 0xC3);

    /* exit_eip: eax is the next eip */
    J->exit_eip = j->p;
    mov_mr(j, 4, CPU(OFF(eip)), RAX);
    alu_rr(j, 4, 6, RAX, RAX);
    jmp_a(j, J->exit);

    /* dispatch: eax is the next eip */
    J->dispatch = j->p;
    alu_mi(j, 8, 7, CPU(OFF(jit_limit)), 0);
    jcc_a(j, 4, J->exit_eip);                                     /* a stop was asked for */
    movzx_rr(j, RCX, RAX, 2);
    shift_ri(j, 4, 4, RCX, 4);
    alu_rm(j, 8, 0, RCX, CPU(OFF(jit_tab)));
    { mop t = M(RCX, 0); O(j, 4, 0x39, 1, RAX, -1, &t, 0); }  /* cmp [rcx], eax */
    jcc_a(j, 5, J->exit_eip);
    jmp_m(j, M(RCX, 8));

    /* link: eax is the next eip, rcx the rel32 of the jmp that came here */
    J->link = j->p;
    movzx_rr(j, RDX, RAX, 2);
    shift_ri(j, 4, 4, RDX, 4);
    alu_rm(j, 8, 0, RDX, CPU(OFF(jit_tab)));
    { mop t = M(RDX, 0); O(j, 4, 0x39, 1, RAX, -1, &t, 0); }  /* cmp [rdx], eax */
    jcc_a(j, 5, J->exit_eip);
    mov_rm(j, 8, RDX, M(RDX, 8));
    mov_rr(j, 8, RAX, RDX);
    alu_rr(j, 8, 5, RAX, RCX);
    alu_ri(j, 8, 5, RAX, 4);
    mov_mr(j, 4, M(RCX, 0), RAX);                                 /* aim the jmp */
    jmp_r(j, RDX);

    /* call_fn: rax = record, rdx = first record of its block, rbp = where
     * to continue. Runs the record's handler with the guest registers in
     * the b32_cpu. */
    J->call_fn = j->p;
    spill(j);
    mov_mr(j, 8, CPU(OFF(cur)), RAX);
    mov_mr(j, 8, CPU(OFF(cur_first)), RDX);
    mov_rm(j, 8, RCX, CPU(OFF(jit_end)));
    alu_rr(j, 8, 5, RCX, R12);
    mov_mr(j, 8, CPU(O_ICOUNT), RCX);                             /* the count, for a fault */
    mx_sync(j);
    x87_sync(j);
    mov_rm(j, 8, RAX, CPU(OFF(cur)));
    mov_rr(j, 8, ARG1, RBX);
    mov_rr(j, 8, ARG2, RAX);
    call_m(j, M(RAX, 0));                                         /* call [rax]: fn */
    reload(j);
    {
        /* The handler may have asked for a stop (a write to translated
         * code, b32_cpu_stop): then the next block must not start. Moving
         * r12 and jit_end down together keeps the count and makes every
         * block head stop. */
        int ok = lab_new(j);
        alu_mi(j, 8, 7, CPU(OFF(jit_limit)), 0);
        jcc_l(j, 5, ok);
        test_rr(j, 8, R12, R12);
        jcc_l(j, 14, ok);                                         /* stopping already */
        mov_ri64(j, RCX, (uint64_t)1 << 62);
        alu_rr(j, 8, 5, R12, RCX);
        { mop m = CPU(OFF(jit_end)); O(j, 8, 0x29, 1, RCX, -1, &m, 0); }   /* sub [jit_end], rcx */
        lab_bind(j, ok);
    }
    jmp_r(j, RBP);

    /* mx_load: loads the guest's MXCSR when it masks every exception */
    J->mx_load = j->p;
    {
        int out = lab_new(j);
        mov_rm(j, 4, RAX, CPU(OFF(mxcsr)));
        alu_ri(j, 4, 4, RAX, 0x1F80);
        alu_ri(j, 4, 7, RAX, 0x1F80);
        jcc_l(j, 5, out);
        { mop m = CPU(OFF(jit_host_mx)); O(j, 4, 0x0FAE, 2, 3, -1, &m, 0); }   /* stmxcsr */
        { mop m = CPU(OFF(mxcsr)); O(j, 4, 0x0FAE, 2, 2, -1, &m, 0); }         /* ldmxcsr */
        mov_mi(j, 1, CPU(OFF(jit_mx_live)), 1);
        lab_bind(j, out);
        jmp_r(j, RBP);
    }

    /* x87_load: gives the host's x87 the guest's state when the guest
     * masks every exception and none is pending */
    J->x87_load = j->p;
    {
        int out = lab_new(j);
        spill(j);
        call_img(j, (const void *)b32_x87_to_image);
        test_rr(j, 4, RAX, RAX);
        jcc_l(j, 4, out);
        { mop m = CPU(OFF(jit_host_fcw)); O(j, 4, 0xD9, 1, 7, -1, &m, 0); }   /* fnstcw */
        { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xDD, 1, 4, -1, &m, 0); }    /* frstor */
        mov_mi(j, 1, CPU(OFF(jit_x87_live)), 1);
        lab_bind(j, out);
        reload(j);
        jmp_r(j, RBP);
    }

    /* mat_dyn: host flags from the lazy state, by cc_op at run time */
    J->mat_dyn = j->p;
    ltab = lab_new(j);
    leager = lab_new(j);
    mov_rm(j, 4, RAX, CPU(OFF(cc_op)));
    alu_ri(j, 4, 7, RAX, 35);
    jcc_l(j, 7, leager);                                          /* ja */
    eb(j, 0x48); eb(j, 0x8D); eb(j, 0x0D); rel_lab(j, ltab);      /* lea rcx, [rip + tab] */
    jmp_m(j, MX(RCX, RAX, 3, 0));
    for (k = 0; k < 36; k++) {
        if (k == 0) lab_bind(j, leager);
        mat[k] = j->p;
        emit_mat(j, (unsigned)k);
        jmp_r(j, RBP);
    }
    while (pos(j) & 7) eb(j, 0xCC);
    lab_bind(j, ltab);
    for (k = 0; k < 36; k++) e64(j, (uint64_t)(uintptr_t)mat[k]);
    for (k = 0; k < j->nfix; k++) {
        int at = j->fix[k].at, to = j->lab[j->fix[k].lab];
        uint32_t rel = (uint32_t)(int32_t)(to - (at + 4));
        memcpy(j->start + at, &rel, 4);
    }
    j->nlab = j->nfix = 0;
}

/* ---- host faults in translated code -------------------------------------- */

#if B32_JIT_TRAPS

#define MAX_ARENAS 64
/* Every arena whose code runs with fast memory. A JIT's own entry and trap
 * table change only on the thread that runs its code, which is the thread
 * a fault in that code arrives on. */
static struct { volatile uintptr_t lo; struct b32_jit *volatile J; } arenas[MAX_ARENAS];
static volatile int traps_installed;

/* Where to continue after a host fault at pc, or 0 when pc is not a trap
 * site of translated code. */
static uintptr_t trap_target(uintptr_t pc)
{
    int i;
    for (i = 0; i < MAX_ARENAS; i++) {
        uintptr_t lo = arenas[i].lo;
        struct b32_jit *J;
        size_t a, b;
        uint32_t off;
        if (!lo || pc - lo >= ARENA_SIZE) continue;
        J = arenas[i].J;
        if (!J) return 0;
        off = (uint32_t)(pc - lo);
        a = 0; b = J->ntrap;
        while (a < b) {
            size_t mid = a + (b - a) / 2;
            if (J->trap[mid].pc < off) a = mid + 1;
            else b = mid;
        }
        if (a < J->ntrap && J->trap[a].pc == off) return lo + J->trap[a].to;
        return 0;
    }
    return 0;
}

#if defined(_WIN32)
static LONG CALLBACK on_fault(EXCEPTION_POINTERS *ep)
{
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION) {
        uintptr_t to = trap_target((uintptr_t)ep->ContextRecord->Rip);
        if (to) {
            ep->ContextRecord->Rip = (DWORD64)to;
            return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static int traps_install(void)
{
    if (traps_installed) return 1;
    if (!AddVectoredExceptionHandler(1, on_fault)) return 0;
    traps_installed = 1;
    return 1;
}
#else
static struct sigaction old_segv, old_bus;
static void on_fault(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = (ucontext_t *)ctx;
    uintptr_t to = trap_target((uintptr_t)uc->uc_mcontext.gregs[REG_RIP]);
    const struct sigaction *old = sig == SIGSEGV ? &old_segv : &old_bus;
    if (to) {
        uc->uc_mcontext.gregs[REG_RIP] = (greg_t)to;
        return;
    }
    /* not ours: whoever was there before */
    if (old->sa_flags & SA_SIGINFO) {
        old->sa_sigaction(sig, si, ctx);
    } else if (old->sa_handler == SIG_DFL) {
        sigaction(sig, old, NULL);       /* the fault happens again, unhandled */
    } else if (old->sa_handler != SIG_IGN) {
        old->sa_handler(sig);
    }
}
static int traps_install(void)
{
    struct sigaction sa;
    if (traps_installed) return 1;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_fault;
    sa.sa_flags = SA_SIGINFO | SA_NODEFER | SA_ONSTACK;
    sigemptyset(&sa.sa_mask);
    if (sigaction(SIGSEGV, &sa, &old_segv) != 0) return 0;
    if (sigaction(SIGBUS, &sa, &old_bus) != 0) { sigaction(SIGSEGV, &old_segv, NULL); return 0; }
    traps_installed = 1;
    return 1;
}
#endif

static int arena_add(struct b32_jit *J)
{
    int i;
    if (!traps_install()) return -1;
    for (i = 0; i < MAX_ARENAS; i++) {
        if (arenas[i].lo) continue;
        arenas[i].J = J;
        arenas[i].lo = (uintptr_t)J->mem;
        return i;
    }
    return -1;
}
static void arena_remove(int slot)
{
    if (slot < 0) return;
    arenas[slot].lo = 0;
    arenas[slot].J = NULL;
}

#else
static int arena_add(struct b32_jit *J) { (void)J; return -1; }
static void arena_remove(int slot) { (void)slot; }
#endif

static int host_ok(void)
{
    /* sahf in 64-bit mode needs CPUID 80000001h:ECX bit 0 */
#if defined(_MSC_VER)
    int r[4];
    __cpuid(r, (int)0x80000000);
    if ((unsigned)r[0] < 0x80000001u) return 0;
    __cpuid(r, (int)0x80000001);
    return r[2] & 1;
#else
    unsigned a, b, c, d;
    if (!__get_cpuid(0x80000001u, &a, &b, &c, &d)) return 0;
    return (int)(c & 1);
#endif
}

static void *code_alloc(size_t n)
{
#if defined(_WIN32)
    return VirtualAlloc(NULL, n, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE);
#else
    void *p = mmap(NULL, n, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? NULL : p;
#endif
}
static void code_free(void *p, size_t n)
{
#if defined(_WIN32)
    (void)n;
    VirtualFree(p, 0, MEM_RELEASE);
#else
    munmap(p, n);
#endif
}

static void tab_clear(b32_cpu *c)
{
    tab_ent *t = (tab_ent *)c->jit_tab;
    uint32_t i;
    for (i = 0; i < TAB_SIZE; i++) { t[i].eip = i ^ 1u; t[i].code = NULL; }
}

int b32_jit_create(b32_cpu *c)
{
    struct b32_jit *J;
    jc *j;
    if (c->jit) return 1;
    if (!host_ok()) return 0;
    J = (struct b32_jit *)calloc(1, sizeof *J);
    if (!J) return 0;
    J->scratch = (jc *)malloc(sizeof(jc));
    c->jit_tab = malloc(TAB_SIZE * sizeof(tab_ent));
    J->mem = (uint8_t *)code_alloc(ARENA_SIZE);
    if (!J->scratch || !c->jit_tab || !J->mem) {
        if (J->mem) code_free(J->mem, ARENA_SIZE);
        free(c->jit_tab);
        free(J->scratch);
        free(J);
        c->jit_tab = NULL;
        return 0;
    }
    j = J->scratch;
    memset(j, 0, sizeof *j);
    j->c = c;
    j->J = J;
    j->start = j->p = J->mem;
    j->end = J->mem + ARENA_SIZE;
    j->istart = -1;
    /* fast memory needs the guest view and a place in the fault handler */
    J->slot = c->mem->gbase ? arena_add(J) : -1;
    J->fast = J->slot >= 0;
    c->jit_mbase = J->fast ? c->mem->gbase : c->mbase;
#if defined(_WIN32)
    {
        /* UNWIND_INFO for the prolog in gen_shared: version 1, prolog 16
         * bytes, 9 codes (latest first): sub rsp,40 then the 8 pushes */
        static const uint8_t ui[24] = {
            0x01, 16, 9, 0,
            16, 0x42,                    /* UWOP_ALLOC_SMALL (40 - 8) / 8 */
            12, 0xF0, 10, 0xE0, 8, 0xD0, 6, 0xC0,   /* r15 r14 r13 r12 */
            4, 0x70, 3, 0x60, 2, 0x50, 1, 0x30,     /* rdi rsi rbp rbx */
            0, 0
        };
        memcpy(j->p, ui, sizeof ui);
        j->p += 32;
    }
#endif
    gen_shared(j, J);
    J->used = J->base_used = ((size_t)(j->p - J->mem) + 15) & ~(size_t)15;
#if defined(_WIN32)
    J->rf.BeginAddress = (DWORD)(J->enter - J->mem);
    J->rf.EndAddress = (DWORD)ARENA_SIZE;
    J->rf.UnwindData = 0;
    J->rf_added = RtlAddFunctionTable(&J->rf, 1, (DWORD64)(uintptr_t)J->mem) ? 1 : 0;
    if (!J->rf_added) {
        arena_remove(J->slot);
        code_free(J->mem, ARENA_SIZE);
        free(c->jit_tab);
        free(J->scratch);
        free(J);
        c->jit_tab = NULL;
        return 0;
    }
#endif
    c->jit = J;
    tab_clear(c);
    return 1;
}

void b32_jit_destroy(b32_cpu *c)
{
    struct b32_jit *J = c->jit;
    if (!J) return;
#if defined(_WIN32)
    if (J->rf_added) RtlDeleteFunctionTable(&J->rf);
#endif
    arena_remove(J->slot);
    free(J->trap);
    code_free(J->mem, ARENA_SIZE);
    free(J->scratch);
    free(J);
    free(c->jit_tab);
    c->jit = NULL;
    c->jit_tab = NULL;
}

void b32_jit_flush(b32_cpu *c)
{
    if (!c->jit) return;
    c->jit->used = c->jit->base_used;
    c->jit->ntrap = 0;
    tab_clear(c);
}

const b32_insn *b32_jit_run(b32_cpu *c, b32_block *b)
{
    tab_ent *t = (tab_ent *)c->jit_tab + (b->eip & (TAB_SIZE - 1));
    enter_fn f = (enter_fn)(uintptr_t)c->jit->enter;
    if (b->eip != c->sentinel) {
        t->eip = b->eip;
        t->code = b->jit;
    }
    return f(c, b->jit);
}

#endif /* B32_HOST_JIT */
