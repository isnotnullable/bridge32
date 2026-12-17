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
 *     code. Integer, x87, MMX and SSE instructions are translated inline; every
 *     other record calls the interpreter's handler, so coverage is complete
 *     and both paths share one definition of each instruction.
 *   - Guest SSE, MMX and x87 arithmetic runs on the host's own units, with
 *     the guest's MXCSR and x87 state loaded while host code runs, and only
 *     while the guest masks every exception. The mm registers are the x87
 *     registers, on the host as on the guest.
 *   - The guest registers live in host registers while host code runs:
 *     eax..edi in r8 r9 r10 r11 rsi rdi r14 r15. rbx holds the b32_cpu,
 *     r12 the instruction count (see below), r13 the host address of guest
 *     address 0; rax rcx rdx and rbp are scratch. Guest registers are
 *     written back to the b32_cpu before every call into C and loaded
 *     again after it. Instructions use them where they are: add eax, [m]
 *     is one host add, of r8d and the operand's host address.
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
 *   - The guest's status flags live in the host's flags, between blocks
 *     too: cmp + jcc is cmp + jcc, wherever the two are. Before C code or
 *     a slow path may look, they are spilled to the b32_cpu's lazy state
 *     (seto + lahf, cc_op LAHF); after a handler, the host's flags are
 *     rebuilt from the lazy state the handler left, when next needed. So
 *     nothing the translator adds on the way from one guest instruction to
 *     the next may touch the host flags: it counts with lea and tests with
 *     jrcxz.
 *   - A block leaves by jumping to the next block's host code: a jmp or
 *     jcc straight to it, once a stub has looked the target up and aimed
 *     the jump (the stub runs once). Returns and indirect jumps go through
 *     the eip map, a sparse table with a slot for every eip (jmp
 *     [emap + eip*8]), which is filled from the direct-mapped eip tables
 *     the run loop keeps; where there is no map, they look in those.
 *   - A block is translated together with blocks it leads to, as one
 *     unit: the way on from a jcc follows it directly, a jmp's target
 *     comes next, and what a jcc jumps to follows later in the same run
 *     of host code, while the unit is small. Inside a unit the translator
 *     knows whether the host's x87 and MXCSR hold the guest's, so a loop
 *     tests for that once and not in every block; a block may be in a
 *     unit twice for it, once for each state. Code that counts on no such
 *     state is its block's host code for every other way in as well.
 *   - r12 counts: its upper 48 bits the instructions retired since host
 *     code was entered (added, with lea, where a block leaves, or where a
 *     chain of blocks inside a unit does; written to stats.instructions
 *     whenever C code may look), its low 16 bits the
 *     steps left to the next poll. Backward jumps and jumps through the
 *     table take a step, so every loop does; at 0 the poll routine stops
 *     host code when the budget is used up or a stop was asked for
 *     (jit_limit = 0), and otherwise starts the next countdown. A budget
 *     can therefore be overrun by the instructions between two polls. A
 *     loop that ends in a compare and a jcc back tests for the poll ahead
 *     of the compare, so that the jcc itself goes to the loop's top; a
 *     stop there leaves the two instructions for the next run. In code
 *     that counts on no x87 or MXCSR state, a jump back inside a unit
 *     may leave its step to a second copy of the code it jumps to, which
 *     takes the step at its own jump back: such a loop tests for the
 *     poll every other time round (put_off). A
 *     handler that asks for a stop (a write to translated code) gets it
 *     right after its own instruction.
 *   - A run of pushes and pops moves esp once (sp_flush), and in the
 *     default pointer mode the x87's pending fip is carried across the
 *     blocks of a unit (fip_goes_on). A call bridge function the embedder
 *     registered is called with the guest's x87 state parked in the
 *     host's (call_fn_fp, b32_jit_unpark).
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
#include "../host.h"

#if !B32_HOST_JIT

int b32_jit_create(b32_cpu *c) { (void)c; return 0; }
void b32_jit_destroy(b32_cpu *c) { (void)c; }
void b32_jit_flush(b32_cpu *c) { (void)c; }
int b32_jit_compile(b32_cpu *c, b32_block *b) { (void)c; (void)b; return 0; }
const b32_insn *b32_jit_run(b32_cpu *c, b32_block *b) { (void)c; (void)b; return NULL; }
void b32_jit_sync(b32_cpu *c) { (void)c; }
void b32_jit_unpark(b32_cpu *c) { (void)c; }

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
enum { ARG1 = RCX, ARG2 = RDX, ARG3 = R8, ARG4 = R9 };
#else
enum { ARG1 = RDI, ARG2 = RSI, ARG3 = RDX, ARG4 = RCX };
#endif

/* host register of guest eax..edi */
static const uint8_t G[8] = { R8, R9, R10, R11, RSI, RDI, R14, R15 };

typedef const b32_insn *(*enter_fn)(b32_cpu *c, void *code);

/* ---- translation state --------------------------------------------------- */

#define MAXL 4096
#define MAXF 8192
#define MAXS 2048
#define MAXT 2048        /* trap sites per unit */
#define MAXU 48          /* blocks per unit */

typedef struct { int base, index, scale; int32_t disp; } mop;

enum { ST_SLOW, ST_SLOW_EXIT, ST_BAIL, ST_XCHK, ST_MX, ST_X87, ST_LINK, ST_POLL, ST_POLL_AHEAD };
/* Code out of line. ST_SLOW (a record through its handler, then back):
 * x87 / mx say the host's x87 / MXCSR must hold the guest's again after
 * the handler; fpend is the record whose fip and fop are not yet in the
 * b32_cpu, or -1; spill: the host's flags go to the lazy state first;
 * remat / respill: the code after the record expects the flags in the
 * host's / in the lazy state as the translator spills them; unret: what
 * r12 has already counted for the records after this one. */
typedef struct {
    int type, lab, back, i, areg, nbytes, slow, x87, mx, fpend, dpend, dbase;
    uint32_t fipa;
    int spa, spb;        /* fip an earlier block of the unit left pending, or 0 */
    int32_t ddisp;
    int spill, remat, respill, sk, dyn, at;
    int32_t unret;
    uint32_t target;
    b32_block *b;         /* the block of record i */
} stub;

/* A block as part of a unit: its host code is at label lab, and counts on
 * the x87 / MXCSR state x87k / mxk says, and on r12 being acc instructions
 * behind (see jc.acc). */
typedef struct { b32_block *b; int lab, x87k, mxk, done; uint32_t acc, gen, top, fip; } unit_blk;

typedef struct jc {
    b32_cpu *c;
    struct b32_jit *J;
    b32_block *b;
    uint8_t *start, *p, *end;
    int full;             /* ran out of code space */
    int toomany;          /* ran out of labels, fixups or stubs */
    int hf, fmem;         /* the guest's flags are in the host's / in the lazy state */
    int sk;               /* with fmem: cc_op known here, or -1 */
    int cur;              /* record being translated */
    int term;             /* it ends the block */
    int slow[2];          /* its slow-path stubs (see slow_label_v), or -1 */
    int back;             /* where they come back to, or -1 */
    int retired;          /* the block's instructions are counted already */
    int polled;           /* ... and the poll is tested for, ahead of the last two records */
    int ahead_at, ahead_lab;   /* that test's jrcxz, and where it leads */
    int32_t unret;        /* ... by this much, while the record before the last is translated */
    int nlab, nfix, nstub;
    /* Fast memory: accesses go unchecked through the guest view (r13) and
     * every host instruction that makes one is a trap site, whose fault
     * continues at its record's slow path. istart: where the instruction
     * being emitted starts when it has a prefix; notrap: its accesses are
     * checked by other means. */
    int fast, istart, notrap, nsite;
    int eacur;            /* the record whose mov r32, [mem] left its address in rdx, or -1 */
    /* gdir: the record's memory operand is left where it is, guest memory
     * at host register gbase plus gdisp (see ea) */
    int gdir, gbase;
    int32_t gdisp;
    struct { int at, lab; } site[MAXT];
    /* Known at this point in the block: the host's x87 holds the guest's
     * (x87k) and the host's MXCSR the guest's (mxk). fpend is the last x87
     * record whose fip and fop are not yet stored, or -1. */
    int x87k, mxk, fpend;
    /* mm0: an MMX instruction earlier in the block left the host's TOP at
     * 0, and no x87 record or handler has run since (see emit_sse) */
    int mm0;
    /* fipin: the address of an x87 record of an earlier block of the unit
     * whose fip is not stored yet (0: none), until this block runs an x87
     * record of its own; kfip: the same for the code the terminator being
     * emitted leads to inside the unit (part of the unit's block key). */
    uint32_t fipin, kfip;
    int spd, spkeep;          /* see sp_flush */
    /* dpend: fdp of the last x87 record with a memory operand is not yet
     * stored; it is guest register dbase (as a host register) plus ddisp */
    int dpend, dbase;
    int32_t ddisp;
    /* The unit: the block asked for and blocks it leads to, translated
     * after it as one run of host code. ext: units may have more than one
     * block; nextu: the block to go on with, right where the last ended,
     * or -1. */
    int ext, nub, nextu;
    /* Instructions of earlier blocks of the unit that r12 has not counted
     * yet. Where the x87 or MXCSR state is known, a block that goes on
     * inside the unit leaves its count to the next one, so a chain of
     * blocks counts once; code that counts on no state has acc 0, as
     * every way into it expects. */
    uint32_t acc;
    /* A loop's jump back may leave its step toward the poll to a copy of
     * the loop (put_off). gen: how many such jumps the code being emitted
     * is behind, top: the address of the last of them; a jump to beyond
     * top has left the loop and is behind nothing. off: the terminator
     * being emitted is such a jump, to offto. */
    uint32_t gen, top, offto;
    int off, rtick, roff;
    unit_blk ub[MAXU];
    int lab[MAXL];
    struct { int at, lab; } fix[MAXF];
    stub st[MAXS];
} jc;

typedef struct { uint32_t pc, to; } trap_ent;   /* arena offsets */

/* A sparse table of host code addresses in parts of `per` bytes: all of it
 * reserved, a part committed on demand with every slot leading to `miss`. */
typedef struct {
    uint8_t *base;
    size_t size, per;
    uint32_t *page;       /* the parts that are there */
    size_t n, cap;
} smap;

struct b32_jit {
    uint8_t *mem;
    size_t used, base_used;
    int fast;             /* guest memory through the guest view, unchecked */
    int units;            /* a block's host code goes on with the blocks it leads to (BRIDGE32_JIT_UNITS=0: not) */
    int slot;             /* in the fault handler's list of arenas, or -1 */
    trap_ent *trap;       /* by pc, ascending */
    size_t ntrap, captrap;
    /* eip -> host code, direct mapped by the low bits of eip: TAB_SIZE
     * 32-bit ~eip, then TAB_SIZE code addresses; then a second table of
     * the same layout, indexed by tab2_slot, for blocks whose slot in the
     * first is taken. In the arena, so that host code reaches it
     * rip-relative. */
    uint8_t *tab;
    /* The shadow of the guest's jump tables. A jump through a table of code
     * addresses, jmp [table + index*4], loads its target from guest memory
     * and then has to find the host code for it. The shadow holds that
     * answer where the jump can load it instead: the 4-byte guest slot at
     * address a has an 8-byte host slot at shadow + 2*a, with the address
     * of the host code for the eip the guest slot holds, or of shadow_miss,
     * which looks it up and fills the slot. The whole 8 GiB are reserved;
     * the two host pages of a guest page are there only while the guest
     * page is mapped, readable and not writable, and it then counts as a
     * page with translated code (B32_PF_CODE), so that whatever changes it
     * flushes the translator and the shadow with it. A jump to a slot
     * whose pages are absent faults and asks b32_jit_run for them. */
    uint8_t *shadow;      /* sh.base */
    smap sh;
    uint8_t *shadow_miss;
    /* The eip map: where a ret or an indirect jump or call finds the host
     * code for the eip it goes to. The 8-byte slot of eip e is at
     * emap + 8*e, with the address of the block's host code, or of
     * emap_miss, which looks in the eip tables and fills the slot. All
     * 32 GiB are reserved; a host page of it, the slots of 512 eips, is
     * there once a jump has asked for it (the jump faults, and
     * b32_jit_run makes the page). */
    uint8_t *emap;        /* em.base */
    smap em;
    uint8_t *emap_miss;
    uint8_t *enter, *exit, *exit_eip, *exit_eip_hf, *link, *dyn2, *poll, *call_fn, *mat_dyn, *mx_load, *x87_load, *hle_go, *hle_go_fp, *call_fn_nx, *call_fn_fp, *call_fn_fd, *call_fn_dir, *sync_c;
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
    s->b = j->b;
    return s;
}

/* ---- guest state helpers ------------------------------------------------- */

/* r12 += d, leaving the host flags alone */
static void r12_add(jc *j, int32_t d)
{
    if (d) lea(j, 8, R12, M(R12, d));
}
/* n more guest instructions have retired; tick: one step toward the next
 * poll as well (see exit_path and exit_dyn, which then test for it). */
static int32_t retire_d(uint32_t n, int tick) { return (int32_t)(n << 16) - (tick ? 1 : 0); }
static void retire(jc *j, uint32_t n, int tick) { r12_add(j, retire_d(n, tick)); }
/* what earlier blocks of the unit left uncounted, for the caller to count */
static uint32_t take_acc(jc *j) { uint32_t a = j->acc; j->acc = 0; return a; }
static void flush_acc(jc *j) { if (j->acc) retire(j, take_acc(j), 0); }
/* a block may leave its count to the next one here */
static int acc_ok(const jc *j) { return j->ext && (j->x87k || j->mxk); }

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
/* Guest memory at the guest address in host register a. For rdx it is the
 * record's memory operand, which ea() may have left where it is: guest
 * memory at [r13 + base register + displacement]. */
static mop gmem(const jc *j, int a)
{
    if (a == RDX && j->gdir) return MX(j->gbase, R13, 0, j->gdisp);
    return MX(a, R13, 0, 0);
}
#define GMEM(a) gmem(j, (a))

static void ld_mem(jc *j, int t, unsigned sz, int areg)
{
    if (sz == 2) mov_rm(j, 4, t, GMEM(areg));
    else movzx_rm(j, t, GMEM(areg), sz == 1 ? 2 : 1);
}
static void st_mem(jc *j, int t, unsigned sz, int areg) { mov_mr(j, SZB(sz), GMEM(areg), t); }

/* a jecxz / jrcxz whose rel8 is bound later */
static int jecxz8(jc *j, int wide)
{
    if (!wide) eb(j, 0x67);
    eb(j, 0xE3);
    eb(j, 0);
    return pos(j) - 1;
}
static void bind8(jc *j, int at)
{
    int d = pos(j) - (at + 1);
    if (d > 127) j->toomany = 1;
    else if (j->start + at < j->end) j->start[at] = (uint8_t)d;
}

/* ---- flags --------------------------------------------------------------- */

/* Sets the host's status flags from the lazy state for cc_op `op`.
 * Uses rax and rcx. */
static void emit_mat(jc *j, unsigned op)
{
    unsigned kind = op & ~3u, s = op & 3u;
    int osz = s == 0 ? 1 : s == 1 ? 2 : 4;
    if (kind == B32_CC_LAHF) {
        mov_rm(j, 4, RAX, CPU(OFF(cc_res)));
        alu_ri(j, 1, 0, RAX, 0x7F);      /* add al, 7Fh: OF = al       */
        eb(j, 0x9E);                     /* sahf                       */
        return;
    }
    if (op == B32_CC_EAGER || s == 3 || kind > B32_CC_LAHF || kind == 0) {
        /* an EFLAGS image: OF through the add trick, the rest with sahf */
        mov_rm(j, 4, RAX, CPU(OFF(eflags)));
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

/* The host's status flags into the lazy state (cc_op LAHF). Uses rax. */
static void spill_seq(jc *j)
{
    setcc_r(j, 0, RAX);                  /* seto al */
    eb(j, 0x9F);                         /* lahf    */
    mov_mr(j, 4, CPU(OFF(cc_res)), RAX);
    mov_mi(j, 4, CPU(OFF(cc_op)), B32_CC_LAHF);
}

/* The guest's status flags are in the host's flags (hf), in the lazy
 * state in the b32_cpu (fmem), or both. Between blocks they are in the
 * host's.
 *
 * fl_spill: C code or a slow path is about to look: the lazy state must
 *           hold them. Uses rax.
 * fl_need:  the next host instruction reads them, or keeps some of them:
 *           the host's flags must hold them. Uses rax, rcx and rbp.
 * fl_set:   a host instruction has just set them all.
 * fl_clobber: the translator's own code is about to destroy the host's. */
static void fl_spill(jc *j)
{
    if (j->fmem) return;
    spill_seq(j);
    j->fmem = 1;
    j->sk = B32_CC_LAHF;
}
static void fl_need(jc *j)
{
    if (j->hf) return;
    if (j->sk >= 0) emit_mat(j, (unsigned)j->sk);
    else call_cont(j, j->J->mat_dyn);
    j->hf = 1;
}
static void fl_set(jc *j) { j->hf = 1; j->fmem = 0; j->sk = -1; }
static void fl_clobber(jc *j) { fl_spill(j); j->hf = 0; }

/* ---- memory -------------------------------------------------------------- */

/* The slow path of the record being translated: its handler runs the whole
 * instruction. v says whether the lazy flag state is current where the
 * jump (or the fault) comes from; when it is not, the stub first spills
 * the host's flags. */
static int slow_label_v(jc *j, int v)
{
    if (j->slow[v] < 0) {
        stub *s = stub_new(j, j->term ? ST_SLOW_EXIT : ST_SLOW);
        s->i = j->cur;
        s->fpend = j->fpend;
        s->fipa = j->fpend < 0 ? j->fipin : 0;
        s->spa = s->spb = j->spd;
        s->dpend = j->dpend; s->dbase = j->dbase; s->ddisp = j->ddisp;
        s->spill = !v;
        s->unret = j->unret - retire_d(j->acc, 0);
        if (!j->term) {
            if (j->back < 0) j->back = lab_new(j);
            s->back = j->back;
        }
        j->slow[v] = (int)(s - j->st);
    }
    return j->st[j->slow[v]].lab;
}
static int slow_label(jc *j) { return slow_label_v(j, j->fmem); }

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
 * trap_site), and so is the alignment an SSE operand needs, which the
 * host instruction requires as well. The caller must make every such
 * access of the record before it changes any guest state.
 *
 * Otherwise it is the interpreter's fast-path test, which jumps to the
 * slow path when it fails. Uses rax and destroys the host flags. */
static void guard_x(jc *j, int a, int n, int mode, int aligned)
{
    int slow;
    if (j->fast) return;
    fl_clobber(j);
    slow = slow_label(j);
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
}
static void guard(jc *j, int a, int n, int mode) { guard_x(j, a, n, mode, 0); }

/* Prepares the record's memory operand, GMEM(RDX): either its guest address
 * goes into edx, or (gdir) the operand stays where it is and edx is not
 * set. 0 for forms left to the handler (16-bit addressing). Segment bases are folded in as constants; a
 * change to one flushes translated code. */
/* An operand at a register plus a displacement this small is addressed in
 * place: both ends of the guest view have that much inaccessible room
 * (B32_GLOW_SIZE below, B32_GUARD_SIZE above, less the longest access), so
 * a sum outside the 4 GiB faults and the slow path does the access. */
#define DIRECT_MAX 32768
static int ea(jc *j, const b32_insn *in)
{
    uint32_t d = in->disp + j->c->seg_base[in->seg];
    if (in->asz16) return 0;
    j->gdir = 0;
    if (j->fast && in->base != B32_NOREG && in->index == B32_NOREG &&
        (int32_t)d >= -DIRECT_MAX && (int32_t)d < DIRECT_MAX) {
        j->gbase = G[in->base];
        j->gdisp = (int32_t)d;
        j->gdir = 1;
        return 1;
    }
    if (in->base == B32_NOREG && in->index == B32_NOREG) mov_ri(j, RDX, d);
    else lea(j, 4, RDX, MX(in->base == B32_NOREG ? -1 : G[in->base],
                           in->index == B32_NOREG ? -1 : G[in->index], in->scale, (int32_t)d));
    return 1;
}

static int ss_flat(const jc *j) { return j->c->seg_base[B32_SS] == 0; }

/* ---- integer instructions ------------------------------------------------ */

/* Guest operands are used where they are: a guest register is a host
 * register (or its low 8 or 16 bits), the memory operand is [r13 + rdx].
 * So most guest instructions become the same host instruction, and one
 * that reads, changes and writes memory faults before it changes anything.
 * Only ah ch dh bh have no host name next to r8..r15: they go through
 * eax's ah. */

enum { K_REG, K_MEM, K_IMM };
typedef struct { int k; int r; uint32_t v; } opd;

static opd o_reg(int r) { opd o; o.k = K_REG; o.r = r; o.v = 0; return o; }
static opd o_mem(void) { opd o; o.k = K_MEM; o.r = 0; o.v = 0; return o; }
static opd o_imm(uint32_t v) { opd o; o.k = K_IMM; o.r = 0; o.v = v; return o; }

static int hi8(opd o, unsigned sz) { return o.k == K_REG && sz == 0 && o.r >= 4; }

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

/* opcode /reg with operand d (not ah..bh) as its r/m */
static void O_d(jc *j, int osz, unsigned opc, int nop, int reg, opd d)
{
    if (d.k == K_MEM) { mop m = GMEM(RDX); O(j, osz, opc, nop, reg, -1, &m, 0); }
    else O(j, osz, opc, nop, reg, G[d.r], NULL, 0);
}
/* eax = the register that holds high-byte register d; then the operand is ah */
static void hi_get(jc *j, opd d) { mov_rr(j, 4, RAX, G[d.r - 4]); }
static void hi_put(jc *j, opd d) { mov_rr(j, 4, G[d.r - 4], RAX); }
/* opcode /reg ah */
static void O_ah(jc *j, unsigned opc, int nop, int reg) { O(j, 1, opc, nop, reg, RAX + 4, NULL, F_NOREX); }

/* The source of a two-operand instruction as a host register (ah..bh
 * through cl), or -1 for an immediate and for memory. */
static int src_reg(jc *j, opd s, unsigned sz)
{
    if (s.k != K_REG) return -1;
    if (hi8(s, sz)) { ld_greg(j, RCX, s.r, 0); return RCX; }
    return G[s.r];
}

/* aop: 0 add 1 or 2 adc 3 sbb 4 and 5 sub 6 xor 7 cmp */
static void emit_alu(jc *j, unsigned aop, unsigned sz, opd d, opd s)
{
    int osz = SZB(sz), sr;
    uint32_t iv = s.v & MASK(sz);

    if (aop == 2 || aop == 3) fl_need(j);
    sr = src_reg(j, s, sz);
    if (hi8(d, sz)) {
        if (s.k == K_MEM) { ld_mem(j, RCX, 0, RDX); sr = RCX; }
        else if (sr >= 0 && sr != RCX) { mov_rr(j, 4, RCX, sr); sr = RCX; }
        hi_get(j, d);
        if (sr >= 0) O_ah(j, aop * 8, 1, RCX);
        else { O_ah(j, 0x80, 1, (int)aop); eb(j, iv); }
        if (aop != 7) hi_put(j, d);
    } else if (d.k == K_MEM) {
        if (sr >= 0) O_d(j, osz, aop * 8 + (osz == 1 ? 0u : 1u), 1, sr, d);
        else alu_mi(j, osz, aop, GMEM(RDX), iv);
    } else {
        if (s.k == K_MEM) alu_rm(j, osz, aop, G[d.r], GMEM(RDX));
        else if (sr >= 0) alu_rr(j, osz, aop, G[d.r], sr);
        else alu_ri(j, osz, aop, G[d.r], iv);
    }
    fl_set(j);
}

/* test d, s: s is a register or an immediate */
static void emit_test(jc *j, unsigned sz, opd d, opd s)
{
    int osz = SZB(sz), sr = src_reg(j, s, sz);
    uint32_t iv = s.v & MASK(sz);
    if (hi8(d, sz)) {
        if (sr >= 0 && sr != RCX) { mov_rr(j, 4, RCX, sr); sr = RCX; }
        hi_get(j, d);
        if (sr >= 0) O_ah(j, 0x84, 1, RCX);
        else { O_ah(j, 0xF6, 1, 0); eb(j, iv); }
    } else if (sr >= 0) {
        O_d(j, osz, osz == 1 ? 0x84 : 0x85, 1, sr, d);
    } else {
        O_d(j, osz, osz == 1 ? 0xF6 : 0xF7, 1, 0, d);
        imm_osz(j, osz, iv);
    }
    fl_set(j);
}

/* group 3 / 4 / 5 single operand, as unary_r */
static void emit_unary(jc *j, int digit, unsigned sz, opd d)
{
    int osz = SZB(sz);
    unsigned opc = digit < 2 ? (osz == 1 ? 0xFE : 0xFF) : (osz == 1 ? 0xF6 : 0xF7);
    if (hi8(d, sz)) { hi_get(j, d); O_ah(j, opc, 1, digit); hi_put(j, d); }
    else O_d(j, osz, opc, 1, digit, d);
}

static void emit_incdec(jc *j, int dec, unsigned sz, opd d)
{
    fl_need(j);                 /* inc and dec keep CF */
    emit_unary(j, dec, sz, d);
    fl_set(j);
}

static void emit_negnot(jc *j, int neg, unsigned sz, opd d)
{
    emit_unary(j, neg ? 3 : 2, sz, d);
    if (neg) fl_set(j);
}

/* shl shr sar rol ror (kinds 0 1 4 5 6 7) */
static void emit_shift(jc *j, const b32_insn *in, unsigned sz, opd d)
{
    int osz = SZB(sz);
    unsigned kind = in->op == 6 ? 4u : in->op, cnt = in->imm & 31u, opc;
    if (!in->imm2 && cnt == 0) {
        if (d.k == K_MEM) ld_mem(j, RAX, sz, RDX);   /* only the read */
        return;
    }
    /* a zero count keeps all flags, and rotates keep SF ZF AF PF */
    if (in->imm2 || kind < 2) fl_need(j);
    if (in->imm2) { mov_rr(j, 4, RCX, G[B32_ECX]); opc = osz == 1 ? 0xD2 : 0xD3; }
    else if (cnt == 1) opc = osz == 1 ? 0xD0 : 0xD1;
    else opc = osz == 1 ? 0xC0 : 0xC1;
    if (hi8(d, sz)) hi_get(j, d);
    if (hi8(d, sz)) O_ah(j, opc, 1, (int)kind);
    else O_d(j, osz, opc, 1, (int)kind, d);
    if (!in->imm2 && cnt != 1) eb(j, cnt);
    if (hi8(d, sz)) hi_put(j, d);
    fl_set(j);
}

static void emit_imul(jc *j, const b32_insn *in, unsigned sz, opd src)
{
    int osz = SZB(sz);
    uint32_t iv = in->imm & MASK(sz);
    if (in->op == 0) {
        O_d(j, osz, 0x0FAF, 2, G[in->reg], src);
    } else if (fits8(osz, iv)) {
        O_d(j, osz, 0x6B, 1, G[in->reg], src);
        eb(j, iv & 0xFF);
    } else {
        O_d(j, osz, 0x69, 1, G[in->reg], src);
        imm_osz(j, osz, iv);
    }
    fl_set(j);
}

/* 32-bit mul, imul, div, idiv of edx:eax by the operand (op 4..7). A
 * division that would fault takes the handler, which raises #DE; nothing
 * is written before the checks. div leaves the flags alone, as the
 * handler does; mul and imul take the host's. */
static void emit_muldiv(jc *j, unsigned op, opd src)
{
    int eax = G[B32_EAX], edx = G[B32_EDX];
    if (op < 6) {
        mov_rr(j, 4, RAX, eax);
        O_d(j, 4, 0xF7, 1, (int)op, src);             /* mul / imul r/m */
        mov_rr(j, 4, eax, RAX);
        mov_rr(j, 4, edx, RDX);
        fl_set(j);
        return;
    }
    fl_clobber(j);
    ld_opd(j, RCX, src, 2);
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
        uint8_t *wide, *done;
        alu_ri(j, 4, 7, RCX, 0xFFFFFFFFu);
        jcc_l(j, 4, slow_label(j));
        /* the usual case follows cdq: the dividend is a 32-bit value, and
         * the 32-bit idiv (much the faster one) cannot overflow */
        mov_rr(j, 4, RAX, eax);
        eb(j, 0x99);                                  /* cdq */
        alu_rr(j, 4, 7, RDX, edx);
        eb(j, 0x75); eb(j, 0); wide = j->p;           /* jne wide */
        unary_r(j, 4, 7, RCX);                        /* idiv ecx */
        eb(j, 0xEB); eb(j, 0); done = j->p;           /* jmp done */
        wide[-1] = (uint8_t)(j->p - wide);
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
        done[-1] = (uint8_t)(j->p - done);
    }
    mov_rr(j, 4, eax, RAX);
    mov_rr(j, 4, edx, RDX);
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
    if (sz == 0 && d.k == K_REG && s.k == K_REG && d.r < 4 && s.r < 4) { mov_rr(j, 1, G[d.r], G[s.r]); return; }
    ld_opd(j, RAX, s, sz);
    emit_mov_to(j, d, RAX, sz);
}

/* xchg of two registers */
static void emit_xchg(jc *j, int a, int b, unsigned sz)
{
    if (sz != 0 || (a < 4 && b < 4)) {
        O(j, SZB(sz), sz == 0 ? 0x86 : 0x87, 1, G[a], G[b], NULL, 0);
        return;
    }
    ld_greg(j, RAX, a, sz);
    ld_greg(j, RCX, b, sz);
    st_greg(j, a, RCX, sz, RDX);
    st_greg(j, b, RAX, sz, RDX);
}

/* For an instruction that changes one status flag where the interpreter
 * keeps the others (bt: CF, bsf: ZF) while the host leaves them undefined:
 * keep_begin takes the flags aside in eax before it, keep_end puts them
 * back with the one flag (setcc code cc, bit `bit` of lahf's byte) from
 * the instruction. Uses rax and rcx. */
static void keep_begin(jc *j)
{
    fl_need(j);
    setcc_r(j, 0, RAX);                  /* seto al */
    eb(j, 0x9F);                         /* lahf    */
}
static void keep_end(jc *j, unsigned cc, unsigned bit)
{
    setcc_r(j, cc, RCX);
    O_ah(j, 0x80, 1, 4); eb(j, ~(1u << bit) & 0xFFu);   /* and ah, ~flag */
    if (bit) shift_ri(j, 1, 4, RCX, bit);
    O_ah(j, 0x08, 1, RCX);                              /* or ah, cl     */
    alu_ri(j, 1, 0, RAX, 0x7F);
    eb(j, 0x9E);                                        /* sahf          */
    fl_set(j);
}

/* A push: GMEM(RDX) is where it stores, then push_done moves esp. */
/* A run of pushes and pops moves esp once: within it rsi stays as it was
 * and spd is what esp has moved by, which the stack accesses add to their
 * displacement. Every other record, and whatever leaves the block, sees
 * rsi brought up to date first (sp_flush); a slow path that starts inside
 * the run brings it up to date for the handler and takes that back before
 * it returns (stub.spa, stub.spb). Only with fast memory and a flat ss. */
static void sp_flush(jc *j)
{
    if (j->spd) lea(j, 4, RSI, M(RSI, j->spd));
    j->spd = 0;
}
static int sp_defer(const jc *j, const b32_insn *in)
{
    unsigned op = in->opcode;
    if (!j->fast || in->two_byte || in->osz != 4 || !ss_flat(j) || j->spd < -1024 || j->spd > 1024) return 0;
    if (op >= 0x50 && op <= 0x57) return in->fn == T->push_r[2] && in->reg != B32_ESP;
    if (op >= 0x58 && op <= 0x5F) return in->fn == T->pop_r[2] && in->reg != B32_ESP;
    if (op == 0x68 || op == 0x6A) return in->fn == T->push_i[2];
    return 0;
}

static void push_addr(jc *j)
{
    j->gdir = 0;
    if (j->fast) { j->gdir = 1; j->gbase = RSI; j->gdisp = j->spd - 4; return; }
    lea(j, 4, RDX, M(RSI, -4));
    guard(j, RDX, 4, GW);
}
static void push_done(jc *j)
{
    if (j->gdir) { j->spd -= 4; if (!j->spkeep) sp_flush(j); }
    else mov_rr(j, 4, RSI, RDX);
    j->gdir = 0;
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

/* The host's x87 / SSE state must hold the guest's (see mx_load and
 * x87_load): tests the flag, and loads the state out of line when it is
 * not there yet. When it cannot be loaded, the record takes its handler. */
static void need_live(jc *j, int type, int32_t off, int *known)
{
    stub *s;
    if (*known) return;
    *known = 1;
    s = stub_new(j, type);
    s->slow = slow_label_v(j, 1);
    s->back = lab_new(j);
    s->spill = !j->fmem;
    s->remat = j->hf;
    s->sk = j->sk;
    s->mx = type == ST_X87 && j->mxk;
    movzx_rm(j, RCX, CPU(off), 1);
    lea(j, 4, RCX, M(RCX, -1));
    eb(j, 0x67); eb(j, 0xE3); eb(j, 5);       /* jecxz: loaded */
    jmp_l(j, s->lab);
    lab_bind(j, s->back);
}
/* SSE instructions run inline only while the host's xmm0..7 and MXCSR
 * hold the guest's, which mx_load arranges when the guest masks every
 * exception (otherwise the handler must produce the exact fault). */
static void need_mx(jc *j) { need_live(j, ST_MX, OFF(jit_mx_live), &j->mxk); }

static void need_x87(jc *j);

/* Runs the guest's MMX, SSE or SSE2 instruction itself: the guest's xmm
 * registers are the host's, and so are its mm registers, which are its
 * x87 registers (see need_x87): only general registers and the memory
 * operand change. The host's MMX instructions do to the host's x87 what
 * the guest's do to the guest's (TOP 0, every tag valid, the exponent of
 * a register written all ones; emms empties the tags), so the x87 state
 * stays exact. */
static int emit_sse(jc *j, const b32_insn *in)
{
    unsigned k = b32_simd_jit_class(in), n = (k >> 8) & 0xFF;
    unsigned pfx = in->rep == 1 ? 0xF3u : in->rep == 2 ? 0xF2u : in->osz == 2 ? 0x66u : 0;
    int reg = (k & B32_SIMDJ_GREG) ? G[in->reg] : in->reg;

    if (in->mem && in->asz16) return 0;
    if (in->fn == b32_h_smov && in->op == M_MOVNTI) {
        ea(j, in);
        guard(j, RDX, 4, GW);
        mov_mr(j, 4, GMEM(RDX), G[in->reg]);
        return 1;
    }
    /* soft_fp: the x87 state never goes to the host's either */
    if (!k || ((k & (B32_SIMDJ_FP | B32_SIMDJ_MM)) && j->c->soft_fp)) return 0;
    if (k & B32_SIMDJ_MM) need_x87(j);    /* first: loading it calls into C */
    if (in->opcode == 0x77) {             /* emms: no ModRM */
        eb(j, 0x0F); eb(j, 0x77);
        j->mm0 = 1;
        return 1;
    }
    if ((k & (B32_SIMDJ_MM | B32_SIMDJ_WR)) == (B32_SIMDJ_MM | B32_SIMDJ_WR) && in->mem && j->fast && !j->mm0) {
        /* An MMX store that faults has set TOP to 0 already (an Intel
         * host does; the tags stay), where the guest's fault leaves the
         * x87 state alone. Where TOP is not known to be 0, the handler
         * does the store unless it is 0. No host flags are touched:
         * ecx = TOP, from the status word. */
        int slow = slow_label(j);
        eb(j, 0xDF); eb(j, 0xE0);                              /* fnstsw ax           */
        O(j, 4, 0x0FB6, 2, RCX, RAX + 4, NULL, F_NOREX);       /* movzx ecx, ah       */
        lea(j, 4, RCX, MX(-1, RCX, 2, 0));                     /* TOP at bits 5..7    */
        movzx_rr(j, RCX, RCX, 1);                              /* movzx ecx, cl       */
        lea(j, 4, RCX, MX(-1, RCX, 3, 0));                     /* TOP at bits 8..10   */
        O(j, 4, 0x0FB6, 2, RCX, RCX + 4, NULL, F_NOREX);       /* movzx ecx, ch       */
        eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                    /* jecxz: TOP is 0     */
        jmp_l(j, slow);
    }
    if (in->mem) {
        ea(j, in);
        guard_x(j, RDX, (int)n, (k & B32_SIMDJ_WR) ? GW : GR, (k & B32_SIMDJ_AL) != 0);
    }
    if (k & B32_SIMDJ_X) need_mx(j);
    if (in->mem) { mop m = GMEM(RDX); sse(j, pfx, in->opcode, reg, -1, &m, 0); }
    else sse(j, pfx, in->opcode, reg, (k & B32_SIMDJ_GRM) ? G[in->rm] : in->rm, NULL, 0);
    if (b32_simd_has_imm8(in->opcode)) eb(j, in->imm & 0xFF);
    if (k & B32_SIMDJ_FLAGS) fl_set(j);
    if (k & B32_SIMDJ_MM) j->mm0 = 1;
    return 1;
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
    /* x87_ptr_fault: inline x87 code runs with every exception masked */
    if (!j->c->x87_ptr_fault) mov_mi(j, 2, CPU(O_FPU(fop)), in->imm2 & 0xFFFF);
}
/* fdp = host register base + disp. Uses rax. */
static void store_fdp(jc *j, int base, int32_t disp)
{
    if (!disp) { mov_mr(j, 4, CPU(O_FPU(fdp)), base); return; }
    lea(j, 4, RAX, M(base, disp));
    mov_mr(j, 4, CPU(O_FPU(fdp)), RAX);
}
/* fdp is left to the last x87 record of a run as well, while its operand
 * is a register plus a constant: nothing between x87 records changes the
 * register (see emit_body and fnstsw ax). Uses rax. */
static void flush_fdp(jc *j)
{
    if (j->dpend) store_fdp(j, j->dbase, j->ddisp);
    j->dpend = 0;
}
static void flush_fip(jc *j)
{
    if (j->fpend >= 0) store_fip(j, j->fpend);
    else if (j->fipin) mov_mi(j, 4, CPU(O_FPU(fip)), j->fipin);
    j->fpend = -1;
    j->fipin = j->kfip = 0;
    flush_fdp(j);
}

/* x87 instructions run inline only while the host's x87 holds the guest's
 * state, which x87_load arranges when the guest masks every exception. It
 * goes back to the b32_cpu before any handler runs and when host code
 * exits. */
static void need_x87(jc *j) { need_live(j, ST_X87, OFF(jit_x87_live), &j->x87k); }

/* Runs the guest's x87 instruction itself: the same opcode and ModRM,
 * with a memory operand moved to its host address. */
static int emit_x87(jc *j, const b32_insn *in)
{
    unsigned k, n, x = (in->imm2 >> 8) & 7, mrm = in->imm2 & 0xFF;
    j->mm0 = 0;
    if (j->c->soft_fp) return 0;
    k = b32_x87_jit_class(in);
    if (!k) return 0;
    n = (k >> 8) & 0xFF;
    if (in->mem && (!(k & (B32_X87J_RD | B32_X87J_WR)) || in->asz16)) return 0;
    if ((k & (B32_X87J_STENV | B32_X87J_LDENV)) && !j->fast) return 0;
    need_x87(j);                           /* first: loading it calls into C */
    if (k & (B32_X87J_STENV | B32_X87J_LDENV)) {
        /* fnstenv and fldenv, as MSVC's C runtime uses around its float
         * helpers: the host's instruction on the guest's memory, which has
         * the control, status and tag words right. fip, fop and fdp are
         * the guest's, which the b32_cpu has (the host's own are of its
         * code). */
        mop m;
        flush_fip(j);
        ea(j, in);
        if (j->gdir) { lea(j, 4, RDX, M(j->gbase, j->gdisp)); j->gdir = 0; }
        m = MX(RDX, R13, 0, 0);
        if (k & B32_X87J_STENV) {
            /* all 28 bytes or none: the last four are tried first, and a
             * fault in the first page happens before anything is stored */
            mov_rm(j, 4, RAX, MX(RDX, R13, 0, 24));
            mov_mr(j, 4, MX(RDX, R13, 0, 24), RAX);
            O(j, 4, 0xD9, 1, 6, -1, &m, 0);                         /* fnstenv */
            mov_rm(j, 4, RAX, CPU(O_FPU(fip)));
            mov_mr(j, 4, MX(RDX, R13, 0, 12), RAX);
            movzx_rm(j, RAX, CPU(OFF(seg_sel) + 2 * B32_CS), 2);
            mov_mr(j, 2, MX(RDX, R13, 0, 16), RAX);
            movzx_rm(j, RAX, CPU(O_FPU(fop)), 2);
            mov_mr(j, 2, MX(RDX, R13, 0, 18), RAX);
            mov_rm(j, 4, RAX, CPU(O_FPU(fdp)));
            mov_mr(j, 4, MX(RDX, R13, 0, 20), RAX);
            movzx_rm(j, RAX, CPU(OFF(seg_sel) + 2 * B32_DS), 2);
            mov_mr(j, 2, MX(RDX, R13, 0, 24), RAX);
            mov_mi(j, 2, MX(RDX, R13, 0, 26), 0xFFFF);
        } else {
            /* a control word that unmasks an exception is the handler's */
            int slow = slow_label(j);
            movzx_rm(j, RCX, m, 2);
            unary_r(j, 4, 2, RCX);
            lea(j, 4, RCX, MX(-1, RCX, 2, 0));
            movzx_rr(j, RCX, RCX, 1);
            eb(j, 0xE3); eb(j, 5);
            jmp_l(j, slow);
            O(j, 4, 0xD9, 1, 4, -1, &m, 0);                         /* fldenv */
            mov_rm(j, 4, RAX, MX(RDX, R13, 0, 12));
            mov_mr(j, 4, CPU(O_FPU(fip)), RAX);
            mov_rm(j, 4, RAX, MX(RDX, R13, 0, 20));
            mov_mr(j, 4, CPU(O_FPU(fdp)), RAX);
            fl_need(j);
            setcc_r(j, 0, RAX);                                     /* seto al */
            eb(j, 0x9F);                                            /* lahf    */
            movzx_rm(j, RCX, MX(RDX, R13, 0, 18), 2);
            alu_ri(j, 4, 4, RCX, 0x7FF);
            mov_mr(j, 2, CPU(O_FPU(fop)), RCX);
            alu_ri(j, 1, 0, RAX, 0x7F);
            eb(j, 0x9E);                                            /* sahf    */
        }
        return 1;
    }
    if (in->mem) {
        ea(j, in);
        guard(j, RDX, (int)n, (k & B32_X87J_WR) ? GW : GR);
    }
    if (in->opcode == 0x9B) return 1;      /* fwait: nothing can be pending */
    if (!(k & B32_X87J_CTRL)) { j->fpend = j->cur; j->fipin = 0; }   /* fip and fop: see flush_fip */
    if (k & B32_X87J_FLDCW) {
        /* a control word that unmasks an exception is the handler's */
        int slow = slow_label(j);
        movzx_rm(j, RCX, GMEM(RDX), 2);
        unary_r(j, 4, 2, RCX);                     /* not ecx          */
        lea(j, 4, RCX, MX(-1, RCX, 2, 0));         /* the six mask bits */
        movzx_rr(j, RCX, RCX, 1);
        eb(j, 0xE3); eb(j, 5);                     /* jrcxz: all set   */
        jmp_l(j, slow);
    }
    /* fcmov reads the flags; fcomi sets some of them */
    if (k & (B32_X87J_FCMOV | B32_X87J_FCOMI)) fl_need(j);
    if (k & B32_X87J_SWAX) flush_fdp(j);           /* eax may be the register */
    if (in->mem) { mop m = GMEM(RDX); O(j, 4, 0xD8u | x, 1, (int)(mrm >> 3) & 7, -1, &m, 0); }
    else { eb(j, 0xD8u | x); eb(j, mrm); }
    if (in->mem && !(k & B32_X87J_CTRL) && !j->c->x87_ptr_fault) {
        /* fdp, after the access: a fault must find the old one */
        uint32_t base = j->c->seg_base[in->seg];
        j->dpend = 0;
        if (j->gdir) { j->dpend = 1; j->dbase = j->gbase; j->ddisp = j->gdisp - (int32_t)base; }
        else if (base) { lea(j, 4, RAX, M(RDX, -(int32_t)base)); mov_mr(j, 4, CPU(O_FPU(fdp)), RAX); }
        else mov_mr(j, 4, CPU(O_FPU(fdp)), RDX);
    }
    if (k & B32_X87J_FCOMI) fl_set(j);
    if (k & B32_X87J_SWAX) mov_rr(j, 2, G[B32_EAX], RAX);
    return 1;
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
            fl_need(j);
            O_d(j, SZB(v), 0x0F40u + in->op, 2, G[in->reg], rm);
            return 1;
        }
        if (op >= 0x90 && op <= 0x9F && in->fn == T->setcc[m]) {
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, 1, GW); }
            fl_need(j);
            if (!hi8(rm, 0)) { O_d(j, 1, 0x0F90u + in->op, 2, 0, rm); return 1; }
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
            if (hi8(rm, ss)) {
                hi_get(j, rm);
                O(j, 4, 0x0F00u | op, 2, RCX, RAX + 4, NULL, F_NOREX);   /* movzx / movsx ecx, ah */
                mov_rr(j, SZB(v), G[in->reg], RCX);
            } else {
                O_d(j, SZB(v), 0x0F00u | op, 2, G[in->reg], rm);
            }
            return 1;
        }
        if (op >= 0xC8 && op <= 0xCF && in->fn == T->bswap && in->osz == 4) {
            if (G[in->reg] & 8) eb(j, 0x41);
            eb(j, 0x0F); eb(j, 0xC8u + (G[in->reg] & 7u));
            return 1;
        }
        if (in->fn == T->nop) return 1;
        if (op == 0xBA && in->fn == T->bt_rm_i[v][m]) {
            /* bt bts btr btc r/m, imm8: the bit is inside the operand */
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(v), in->op ? GRW : GR); }
            keep_begin(j);
            O_d(j, SZB(v), 0x0FBA, 2, 4 + in->op, rm);
            eb(j, in->imm & 0xFF);
            keep_end(j, 2, 0);
            return 1;
        }
        if ((op & 0xE7) == 0xA3 && !m && in->fn == T->bt_rm_r[v][0]) {
            /* ... r, r */
            keep_begin(j);
            O(j, SZB(v), 0x0F00u | op, 2, G[in->reg], G[in->rm], NULL, 0);
            keep_end(j, 2, 0);
            return 1;
        }
        if ((op & 0xE7) == 0xA3 && m && v == 2 && j->fast && in->fn == T->bt_rm_r[2][1]) {
            /* ... [m], r32: the bit is up to 2^31 bits before or after the
             * operand, which the host instruction works out the same way.
             * That stays inside the guest view and its two reserved ends
             * (256 MiB each way), where the page protection decides. */
            if (!ea(j, in)) return 0;
            keep_begin(j);
            O_d(j, 4, 0x0F00u | op, 2, G[in->reg], rm);
            keep_end(j, 2, 0);
            return 1;
        }
        if ((op == 0xBC || op == 0xBD) && v == 2 && in->fn == T->bsf[2][m]) {
            /* bsf / bsr: a zero source leaves the destination alone */
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, 4, GR); }
            keep_begin(j);
            O_d(j, 4, 0x0F00u | op, 2, G[in->reg], rm);
            keep_end(j, 4, 6);
            return 1;
        }
        if ((op == 0xA4 || op == 0xA5 || op == 0xAC || op == 0xAD) && v == 2 && in->fn == T->shld[2][m]) {
            unsigned cnt = in->imm & 31u;
            if (m) {
                if (!ea(j, in)) return 0;
                guard(j, RDX, 4, in->imm2 || cnt ? GRW : GR);
            }
            if (!in->imm2 && cnt == 0) {
                if (m) ld_mem(j, RAX, 2, RDX);           /* only the read */
                return 1;
            }
            fl_need(j);                                  /* a zero count keeps the flags */
            if (in->imm2) mov_rr(j, 4, RCX, G[B32_ECX]);
            O_d(j, 4, 0x0F00u | op, 2, G[in->reg], rm);
            if (!in->imm2) eb(j, cnt);
            fl_set(j);
            return 1;
        }
        if (op == 0xAE && m && in->fn == b32_h_stmxcsr) {
            /* the host's MXCSR is the guest's while SSE state is loaded */
            if (!ea(j, in)) return 0;
            guard(j, RDX, 4, GW);
            need_mx(j);
            { mop mm = GMEM(RDX); O(j, 4, 0x0FAE, 2, 3, -1, &mm, 0); }
            return 1;
        }
        return 0;
    }
    if (op == 0xD7 && in->fn == T->xlat && !in->asz16) {
        movzx_rr(j, RAX, G[B32_EAX], 1);
        j->gdir = 0;
        lea(j, 4, RDX, MX(G[B32_EBX], RAX, 0, (int32_t)j->c->seg_base[in->seg]));
        guard(j, RDX, 1, GR);
        movzx_rm(j, RAX, GMEM(RDX), 1);
        mov_rr(j, 1, G[B32_EAX], RAX);
        return 1;
    }
    if (op == 0x9E && in->fn == T->sahf) {
        fl_need(j);                          /* sahf keeps OF */
        mov_rr(j, 4, RAX, G[B32_EAX]);
        eb(j, 0x9E);
        fl_set(j);
        return 1;
    }
    if (op == 0x9F && in->fn == T->lahf) {
        fl_need(j);
        mov_rr(j, 4, RAX, G[B32_EAX]);
        eb(j, 0x9F);
        mov_rr(j, 4, G[B32_EAX], RAX);
        return 1;
    }
    if ((op == 0xF5 && in->fn == T->cmc) || (op == 0xF8 && in->fn == T->clc) ||
        (op == 0xF9 && in->fn == T->stc)) {
        fl_need(j);
        eb(j, op);
        fl_set(j);
        return 1;
    }

    if (op < 0x40 && (op & 7) < 6) {           /* add or adc sbb and sub xor cmp */
        unsigned aop = op >> 3, f = op & 7;
        s = (f & 1) ? v : 0;
        if (f < 2) {
            if (in->fn != T->alu_rm_r[aop][s][m]) return 0;
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), aop == 7 ? GR : GRW); }
            emit_alu(j, aop, s, rm, o_reg(in->reg));
        } else if (f < 4) {
            if (in->fn != T->alu_r_rm[aop][s][m]) return 0;
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GR); }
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
        if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), in->reg == 7 ? GR : GRW); }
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
            if (m) { if (!ea(j, in)) return 0; guard(j, RDX, SZB(s), GRW); }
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
            push_done(j);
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
        if (m && s == 2 && !j->gdir) j->eacur = j->cur;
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
        emit_xchg(j, 0, in->reg, v);
        return 1;
    case 0x86: case 0x87:
        s = op & 1 ? v : 0;
        if (m || in->fn != T->xchg_rm_r[s][0]) return 0;
        emit_xchg(j, in->rm, in->reg, s);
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
        push_done(j);
        return 1;
    case 0x58: case 0x59: case 0x5A: case 0x5B: case 0x5C: case 0x5D: case 0x5E: case 0x5F:
        if (v != 2 || in->fn != T->pop_r[2] || !ss_flat(j)) return 0;
        guard(j, RSI, 4, GR);
        if (in->reg != B32_ESP) {
            /* a load that faults leaves its register alone */
            mov_rm(j, 4, G[in->reg], MX(RSI, R13, 0, j->spd));
            j->spd += 4;
            if (!j->spkeep) sp_flush(j);
            return 1;
        }
        mov_rm(j, 4, RAX, GMEM(RSI));
        lea(j, 4, RSI, M(RSI, 4));
        mov_rr(j, 4, G[in->reg], RAX);
        return 1;
    case 0x68: case 0x6A:
        if (v != 2 || in->fn != T->push_i[2] || !ss_flat(j)) return 0;
        push_addr(j);
        mov_mi(j, 4, GMEM(RDX), in->imm);
        push_done(j);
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
    case 0xA4: case 0xA5: case 0xAA: case 0xAB:
        /* movs and stos, one element: the step follows DF at run time */
        s = op & 1 ? v : 0;
        if (in->rep || in->asz16 || j->c->seg_base[B32_ES] || in->fn != T->strop[op < 0xAA ? 0 : 2][s]) return 0;
        if (op < 0xAA && j->c->seg_base[in->seg]) return 0;
        fl_clobber(j);
        if (op < 0xAA) guard(j, G[B32_ESI], SZB(s), GR);
        guard(j, G[B32_EDI], SZB(s), GW);
        if (op < 0xAA) {
            ld_mem(j, RAX, (unsigned)s, G[B32_ESI]);
            st_mem(j, RAX, (unsigned)s, G[B32_EDI]);
        } else {
            st_mem(j, G[B32_EAX], (unsigned)s, G[B32_EDI]);
        }
        mov_rm(j, 4, RCX, CPU(OFF(eflags)));
        alu_ri(j, 4, 4, RCX, B32_FLAG_DF);
        shift_ri(j, 4, 5, RCX, 9 - s);                  /* twice the size when DF is set */
        if (op < 0xAA) {
            lea(j, 4, G[B32_ESI], M(G[B32_ESI], SZB(s)));
            alu_rr(j, 4, 5, G[B32_ESI], RCX);
        }
        lea(j, 4, G[B32_EDI], M(G[B32_EDI], SZB(s)));
        alu_rr(j, 4, 5, G[B32_EDI], RCX);
        return 1;
    case 0xFC: case 0xFD:
        if (in->fn != (op == 0xFC ? T->cld : T->std_)) return 0;
        fl_clobber(j);
        if (op == 0xFC) alu_mi(j, 4, 4, CPU(OFF(eflags)), ~(uint32_t)B32_FLAG_DF);
        else alu_mi(j, 4, 1, CPU(OFF(eflags)), B32_FLAG_DF);
        return 1;
    default:
        return 0;
    }
}

/* ---- block ends ---------------------------------------------------------- */

/* Blocks jump straight to each other, with the guest's flags in the
 * host's. Nothing on these paths may change the host flags: counting is
 * done with lea, tests with jrcxz. */

static int backward(const jc *j, uint32_t target)
{
    return target <= j->b->insn[j->b->n - 1].addr;
}

/* The slot of the eip in eax in the second eip table, into ebp: the top
 * 16 bits of eip * 9^5 (as bswap brings them down), which tells apart the
 * eips that share a slot of the first table. Must match tab2_slot. */
static void tab2_index(jc *j)
{
    int k;
    lea(j, 4, RBP, MX(RAX, RAX, 3, 0));
    for (k = 0; k < 4; k++) lea(j, 4, RBP, MX(RBP, RBP, 3, 0));
    eb(j, 0x0F); eb(j, 0xC8 + RBP);                     /* bswap ebp */
    movzx_rr(j, RBP, RBP, 2);
}
static size_t tab2_slot(uint32_t eip)
{
    uint32_t p = eip * 59049u;
    return (p >> 24) | ((p >> 16) & 0xFFu) << 8;
}

/* lea rdx, [the eip table] */
static void lea_tab(jc *j)
{
    eb(j, 0x48); eb(j, 0x8D); eb(j, 0x15);
    rel_abs(j, j->J->tab);
}

/* The rel32 of a jmp or jcc (whose opcode is out already) to the block at
 * `target`: aimed at a stub that looks the block up and re-aims the jump
 * at it, so the stub runs once. */
static void link_rel(jc *j, uint32_t target)
{
    stub *s = stub_new(j, ST_LINK);
    s->target = target;
    s->at = pos(j);
    rel_lab(j, s->lab);
}

/* Leaves for a known eip. check: this exit took a step toward the poll
 * (retire with tick), so it tests for it. A poll that does not stop comes
 * back to the jump. */
static void exit_path(jc *j, uint32_t target, int check)
{
    stub *p = NULL;
    if (check) {
        p = stub_new(j, ST_POLL);
        p->target = target;
        p->back = lab_new(j);
        O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);          /* movzx ecx, r12w */
        eb(j, 0xE3); eb(j, 5);                          /* jrcxz: poll     */
        lab_bind(j, p->back);
    }
    eb(j, 0xE9);
    link_rel(j, target);
    if (p) jmp_l(j, p->lab);
}

/* The label of the block at `target` as part of this unit, for the x87 and
 * MXCSR state known here, or -1: the block joins the unit if it is not in
 * it yet and the unit may still grow. fall: the caller is at the end of
 * its block; -2 then says that the target's code comes next, right here. */
#define UNIT_BYTES 2048
/* gen and top of the code a jump to target from here leads to */
static void edge_key(const jc *j, uint32_t target, uint32_t *g, uint32_t *t)
{
    *g = j->gen; *t = j->top;
    if (j->off && target == j->offto) {
        uint32_t at = j->b->insn[j->b->n - 1].addr;
        ++*g;
        if (at > *t) *t = at;
    } else if (*g && target > *t) {
        *g = 0; *t = 0;
    }
}
/* a jump to target that leaves the unit owes the step toward the poll */
static int owes_tick(const jc *j, uint32_t target)
{
    return (j->off && target == j->offto) || (j->gen && target <= j->top);
}

static int unit_label(jc *j, uint32_t target, int fall)
{
    int k;
    uint32_t g, t;
    if (!j->ext) return -1;
    edge_key(j, target, &g, &t);
    for (k = 0; k < j->nub; k++)
        if (j->ub[k].b->eip == target && j->ub[k].x87k == j->x87k && j->ub[k].mxk == j->mxk && j->ub[k].acc == j->acc &&
            j->ub[k].gen == g && j->ub[k].top == t && j->ub[k].fip == j->kfip) break;
    if (k == j->nub) {
        b32_block *b;
        if (j->nub >= MAXU || pos(j) > UNIT_BYTES || j->nlab > MAXL / 2 || j->nfix > MAXF / 2 ||
            j->nstub > MAXS / 2 || j->nsite > MAXT / 2 || target == j->c->sentinel) return -1;
        b = b32_block_peek(j->c, target);
        if (!b) return -1;
        /* host code that counts on nothing serves every way into its
         * block, so there is one of it: b32_jit_compile hands this unit's
         * to the block, and a block that has its own is jumped to */
        if (b->jit && !j->x87k && !j->mxk && !g && !j->kfip) return -1;
        j->ub[k].b = b;
        j->ub[k].lab = lab_new(j);
        j->ub[k].x87k = j->x87k;
        j->ub[k].mxk = j->mxk;
        j->ub[k].done = 0;
        j->ub[k].acc = j->acc;
        j->ub[k].gen = g;
        j->ub[k].top = t;
        j->ub[k].fip = j->kfip;
        j->nub++;
    }
    if (fall && !j->ub[k].done) { j->nextu = k; return -2; }
    return j->ub[k].lab;
}

/* Leaves a block for a known eip, as exit_path does, but stays in the unit
 * when the target is part of it. last: nothing of the block follows, so
 * the target's code may. */
static void leave(jc *j, uint32_t target, int check, int last)
{
    int lab = unit_label(j, target, last && !check);
    stub *p;
    if (lab == -2) return;
    if (lab < 0) {
        flush_acc(j);
        /* a pending fip is stored on this way out; other ways keep it */
        if (j->kfip) mov_mi(j, 4, CPU(O_FPU(fip)), j->kfip);
        if (!check && owes_tick(j, target)) { r12_add(j, -1); check = 1; }
        exit_path(j, target, check);
        return;
    }
    if (!check) { jmp_l(j, lab); return; }
    p = stub_new(j, ST_POLL);
    p->fipa = j->kfip;
    p->target = target;
    p->back = lab_new(j);
    O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);              /* movzx ecx, r12w */
    eb(j, 0xE3); eb(j, 5);                              /* jrcxz: poll     */
    lab_bind(j, p->back);
    jmp_l(j, lab);
    jmp_l(j, p->lab);
}

/* jmp [mem] can go through the shadow of the jump tables: the operand is a
 * 4-byte slot at a multiple of 4, for all the instruction says. */
static int shadow_ok(const jc *j, const b32_insn *in)
{
    uint32_t d = in->disp + j->c->seg_base[in->seg];
    if (!j->fast || !j->J->shadow || in->asz16 || in->base != B32_NOREG || (d & 3)) return 0;
    if (in->index != B32_NOREG) return in->scale == 2;
    /* one slot: only when it can have a shadow */
    return (j->c->mem->pflags[d >> 12] & (B32_PF_MAPPED | B32_PF_R | B32_PF_W)) == (B32_PF_MAPPED | B32_PF_R);
}

/* A jump through a jump table: the host code's address from the table's
 * shadow. The slot's guest address is m's operand, or is in rdx already
 * (m NULL). The jump faults when the slot has no shadow, and the slot
 * leads to shadow_miss when it is not filled yet. What follows this is the
 * usual way, for when the poll is due or the shadow gave up. */
static void emit_shadow_jmp(jc *j, const b32_insn *in, const b32_insn *m, uint32_t real)
{
    int32_t rd = retire_d(real, 1);
    int jz, l8, at, lf = lab_new(j);
    fl_need(j);
    r12_add(j, rd);
    O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);              /* movzx ecx, r12w */
    jz = pos(j);
    l8 = jecxz8(j, 1);                                  /* jrcxz: the usual way */
    if (!m) {
        mov_rr(j, 4, RBP, RDX);
    } else {
        uint32_t d = m->disp + j->c->seg_base[m->seg];
        if (m->index == B32_NOREG) mov_ri(j, RBP, d);
        else lea(j, 4, RBP, MX(-1, G[m->index], 2, (int32_t)d));
    }
    mov_ri64(j, RDX, (uint64_t)(uintptr_t)j->J->shadow);
    at = pos(j);
    jmp_m(j, MX(RDX, RBP, 1, 0));
    if (j->nsite >= MAXT) { j->toomany = 1; return; }
    j->site[j->nsite].at = at;
    j->site[j->nsite].lab = lf;
    j->nsite++;
    /* no shadow there: b32_jit_run makes one, or turns the jrcxz into a
     * jmp; then this instruction again */
    lab_bind(j, lf);
    r12_add(j, retire_d(real - 1, 0) - rd);
    eb(j, 0x48); eb(j, 0x8D); eb(j, 0x15);              /* lea rdx, [the jrcxz] */
    e32(j, (uint32_t)(int32_t)(jz - (pos(j) + 4)));
    mov_mr(j, 8, CPU(OFF(jit_sh_site)), RDX);
    mov_mr(j, 4, CPU(OFF(jit_sh_ea)), RBP);
    mov_ri(j, RAX, in->addr);
    jmp_a(j, j->J->exit_eip_hf);
    bind8(j, l8);
    r12_add(j, -rd);
}

/* Leaves for the eip in eax, after n more instructions: through the eip
 * table, or to the run loop when the block is not there. */
static void exit_dyn(jc *j, uint32_t n)
{
    stub *p = stub_new(j, ST_POLL);
    int l8;
    p->dyn = 1;
    p->back = lab_new(j);
    retire(j, n, 1);
    O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);              /* movzx ecx, r12w */
    l8 = jecxz8(j, 1);                                  /* jrcxz: poll     */
    lab_bind(j, p->back);
    if (j->fast && j->J->emap) {
        /* through the eip map: the jump faults when the target's page
         * has no map yet, which the run loop then makes */
        int at, lf = lab_new(j);
        mov_ri64(j, RDX, (uint64_t)(uintptr_t)j->J->emap);
        at = pos(j);
        jmp_m(j, MX(RDX, RAX, 3, 0));
        if (j->nsite >= MAXT) { j->toomany = 1; return; }
        j->site[j->nsite].at = at;
        j->site[j->nsite].lab = lf;
        j->nsite++;
        bind8(j, l8);
        jmp_l(j, p->lab);
        lab_bind(j, lf);
        mov_mr(j, 4, CPU(OFF(jit_em_eip)), RAX);
        mov_mi(j, 1, CPU(OFF(jit_em_want)), 1);
        jmp_a(j, j->J->exit_eip_hf);
        return;
    }
    O(j, 4, 0x0FB7, 2, RBP, RAX, NULL, 0);              /* movzx ebp, ax   */
    lea_tab(j);
    mov_rm(j, 4, RCX, MX(RDX, RBP, 2, 0));              /* ~eip of the entry */
    lea(j, 4, RCX, MX(RCX, RAX, 0, 1));                 /* eax - its eip   */
    eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                 /* jecxz: found    */
    jmp_a(j, j->J->dyn2);
    jmp_m(j, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 4)));
    bind8(j, l8);
    jmp_l(j, p->lab);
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
    if (in->fn == T->hle) return in->imm < (uint32_t)c->hle_count;
    return 0;
}

/* Whether the block's exits take a step toward the poll: every way around
 * a loop passes a backward jump or a jump through the table. */
/* A jump back inside the unit can leave its step toward the poll to a
 * copy of the code it jumps to: the loop then tests for the poll every
 * other time round. The copy is behind by that one jump (gen) and may not
 * put off another, so every way round still meets a test. Only where no
 * x87 or MXCSR state is counted on: there the copies cost the units more
 * room than the tests cost time. */
static int put_off(jc *j, const b32_insn *in)
{
    if (!j->ext || j->retired || j->gen || j->acc || j->x87k || j->mxk) return 0;
    j->off = 1; j->offto = in->imm;
    if (unit_label(j, in->imm, 0) < 0) j->off = 0;
    return j->off;
}

static int term_tick(jc *j, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    j->off = 0;
    if ((uint32_t)(in - j->b->insn) >= j->b->real) return backward(j, in->imm);
    if (in->fn == T->call[2]) return backward(j, in->imm) || owes_tick(j, in->imm);
    if ((in->fn == T->jmp || in->fn == T->jcc) && backward(j, in->imm) && !backward(j, next) && put_off(j, in)) return 0;
    if (in->fn == T->jmp) return backward(j, in->imm);
    if (in->fn == T->jcc) return backward(j, in->imm) || backward(j, next);
    if (in->fn == T->loop) return backward(j, in->imm) || backward(j, next) || j->gen;
    return 1;
}

static void call_handler(jc *j, int i);

/* The host's flags from the lazy state after a host function: nearly
 * always still what was spilled before the call. Uses rax and rcx. */
static void mat_after_call(jc *j)
{
    int same = lab_new(j), done = lab_new(j);
    alu_mi(j, 4, 7, CPU(OFF(cc_op)), B32_CC_LAHF);
    jcc_l(j, 4, same);
    call_cont(j, j->J->mat_dyn);
    jmp_l(j, done);
    lab_bind(j, same);
    emit_mat(j, B32_CC_LAHF);
    lab_bind(j, done);
}

/* A call to a leaf host function (b32_hle_entry): its handler runs from
 * host code, and the thunk's ret, when it follows, runs inline. Whatever
 * the run loop checks between blocks sends control back to it. */
static void emit_leaf_hle(jc *j, const b32_insn *in)
{
    uint32_t next = in->addr + in->len;
    const uint8_t *nb = j->c->mem->base + next;
    int out = lab_new(j), dyn = lab_new(j), usual = lab_new(j), called = lab_new(j);
    const struct b32_hle_entry *he = &j->c->hle[in->imm];
    int ret_n = -1;
    flush_acc(j);
    if (ss_flat(j) && b32_mem_host_ptr(j->c->mem, next, 3)) {
        if (nb[0] == 0xC3) ret_n = 0;
        else if (nb[0] == 0xC2) ret_n = nb[1] | nb[2] << 8;
    }
    fl_spill(j);
    if (he->leaf == 2 && he->dfn && ss_flat(j)) {
        /* a call bridge function with 32-bit arguments on the stack: they
         * are copied here and call_fn_dir calls it, without the handler
         * and the bridge's dispatch in between */
        unsigned i, n = he->dn;
        if (n) {
            /* all of them in one readable page, or the usual way */
            lea(j, 4, RAX, M(RSI, 4));
            mov_rr(j, 4, RCX, RAX);
            alu_ri(j, 4, 4, RCX, 0xFFF);
            alu_ri(j, 4, 7, RCX, 0x1000 - 4 * n);
            jcc_l(j, 7, usual);                                   /* ja */
            shift_ri(j, 4, 5, RAX, 12);
            alu_rm(j, 8, 0, RAX, CPU(OFF(pflags)));
            { mop m = M(RAX, 0); O(j, 1, 0xF6, 1, 0, -1, &m, 0); eb(j, B32_PF_R); }
            jcc_l(j, 4, usual);
        }
        j->notrap = 1;
        for (i = 0; i < n; i++) {
            mov_rm(j, 4, RAX, MX(RSI, R13, 0, (int32_t)(4 + 4 * i)));
            mov_mr(j, 8, CPU(OFF(jit_args) + (int32_t)(8 * i)), RAX);
        }
        j->notrap = 0;
        mov_mi(j, 8, CPU(OFF(jit_args) + (int32_t)(8 * n)), 0);
        mov_mi(j, 4, CPU(OFF(eip)), next);
        mov_ri64(j, RAX, (uint64_t)(uintptr_t)in);
        mov_ri64(j, RDX, (uint64_t)(uintptr_t)&j->b->insn[0]);
        mov_ri(j, RCX, in->imm);
        call_cont(j, j->J->call_fn_dir);
        jmp_l(j, called);
    }
    lab_bind(j, usual);
    mov_ri64(j, RAX, (uint64_t)(uintptr_t)in);
    mov_ri64(j, RDX, (uint64_t)(uintptr_t)&j->b->insn[0]);
    call_cont(j, he->leaf == 2 ? j->J->call_fn_nx : he->leaf == 3 ? j->J->call_fn_fp :
                 he->leaf == 4 ? j->J->call_fn_fd : j->J->call_fn);
    lab_bind(j, called);
    jcc_l(j, 4, out);                                   /* a stop was asked for */
    alu_mi(j, 4, 7, CPU(OFF(exit) + (int32_t)offsetof(b32_exit_info, reason)), 0);
    jcc_l(j, 5, out);
    alu_mi(j, 1, 7, CPU(OFF(flush_req)), 0);
    jcc_l(j, 5, out);
    mov_rm(j, 4, RAX, CPU(OFF(code_gen)));
    mov_rm(j, 8, RCX, CPU(OFF(mem)));
    alu_rm(j, 4, 7, RAX, M(RCX, (int32_t)offsetof(struct b32_mem, code_gen)));
    jcc_l(j, 5, out);
    if (ret_n >= 0) {
        /* ret [n] at the address the handler returns to */
        alu_mi(j, 4, 7, CPU(OFF(eip)), next);
        jcc_l(j, 5, dyn);
        mov_rr(j, 4, RAX, RSI);
        shift_ri(j, 4, 5, RAX, 12);
        alu_rm(j, 8, 0, RAX, CPU(OFF(pflags)));
        { mop m = M(RAX, 0); O(j, 1, 0xF6, 1, 0, -1, &m, 0); eb(j, B32_PF_R); }
        jcc_l(j, 4, dyn);
        O(j, 1, 0xF6, 1, 0, RSI, NULL, F_BM);                     /* test sil, 3 */
        eb(j, 3);
        jcc_l(j, 5, dyn);
        mat_after_call(j);
        j->notrap = 1;                                            /* tested just above */
        mov_rm(j, 4, RAX, GMEM(RSI));
        j->notrap = 0;
        lea(j, 4, RSI, M(RSI, 4 + ret_n));
        exit_dyn(j, j->b->real + 1);         /* and the ret */
        lab_bind(j, dyn);
    }
    mat_after_call(j);
    mov_rm(j, 4, RAX, CPU(OFF(eip)));
    exit_dyn(j, j->b->real);
    lab_bind(j, out);
    retire(j, j->b->real, 0);
    mov_rm(j, 4, RAX, CPU(OFF(eip)));
    jmp_a(j, j->J->exit_eip);
}

/* Whether a block has an x87 record */
static int has_x87(const b32_block *b)
{
    uint32_t i;
    for (i = 0; i < b->real; i++)
        if (!b->insn[i].two_byte && b->insn[i].opcode >= 0xD8 && b->insn[i].opcode <= 0xDF) return 1;
    return 0;
}
/* The fip of the last x87 record need not be stored at a jmp or jcc whose
 * ways on are blocks with x87 records of their own, which replace it:
 * inside the unit it stays pending (those blocks are translated for it,
 * and store it where something can look), and a way out of the unit
 * stores it. Not with BRIDGE32_X87_POINTERS=exact, where fop and fdp are
 * pending with it. */
static int fip_goes_on(jc *j, const b32_insn *in)
{
    const b32_block *b;
    uint32_t next = in->addr + in->len;
    int cond = in->fn == T->jcc && (uint32_t)j->cur < j->b->real;
    if (!j->ext || !j->c->x87_ptr_fault || j->dpend || !(j->fpend >= 0 || j->fipin)) return 0;
    if (!cond && !((uint32_t)j->cur >= j->b->real || in->fn == T->jmp)) return 0;
    b = b32_block_peek(j->c, in->imm);
    if (!b || !has_x87(b)) return 0;
    if (cond) {
        b = b32_block_peek(j->c, next);
        if (!b || !has_x87(b)) return 0;
    }
    return 1;
}

static void emit_term(jc *j, const b32_insn *in)
{
    uint32_t next = in->addr + in->len, real = j->b->real;
    /* what the block counted early with stands */
    int tick = j->retired ? j->rtick : term_tick(j, in);
    int pend = j->fpend;
    if (j->retired) { j->off = j->roff; j->offto = in->imm; }
    if (!(j->fast && (uint32_t)j->cur < real && (in->fn == T->call[2] || in->fn == T->ret[2]))) sp_flush(j);
    if (tick) j->gen = j->top = 0;
    if (fip_goes_on(j, in)) j->kfip = j->fpend >= 0 ? j->b->insn[j->fpend].addr : j->fipin;
    else flush_fip(j);
    if (in->fn == T->hle && (uint32_t)j->cur < real) {
        if (j->c->hle[in->imm].leaf) { emit_leaf_hle(j, in); return; }
        /* Any other host function may run guest code itself, and that can
         * throw this block away: nothing of the block runs after the
         * call. hle_go continues at the eip the function leaves. */
        fl_spill(j);
        retire(j, real - 1 + take_acc(j), 0);
        mov_ri64(j, RAX, (uint64_t)(uintptr_t)in);
        jmp_a(j, j->c->hle[in->imm].park ? j->J->hle_go_fp : j->J->hle_go);
        return;
    }
    if ((uint32_t)j->cur >= real || in->fn == T->jmp) {
        fl_need(j);
        if (!tick && acc_ok(j)) j->acc += real;
        else retire(j, real + take_acc(j), tick);
        leave(j, in->imm, tick, 1);
        return;
    }
    if (in->fn == T->jcc) {
        fl_need(j);
        if (!j->retired) {
            if (!tick && acc_ok(j)) j->acc += real;
            else retire(j, real + take_acc(j), tick);
        }
        if (!tick || j->polled) {
            int lab = unit_label(j, in->imm, 0), k;
            /* a jump that leaves the unit wants everything counted */
            if (lab < 0) { flush_acc(j); flush_fip(j); }
            /* the way on is to code this unit has already: the jcc goes
             * there, and what it jumped to can follow */
            for (k = 0; j->polled != 1 && k < j->nub; k++) {
                unit_blk *ub = &j->ub[k];
                uint32_t g, t;
                edge_key(j, next, &g, &t);
                if (ub->b->eip == next && ub->done && ub->x87k == j->x87k && ub->mxk == j->mxk && ub->acc == j->acc &&
                    ub->gen == g && ub->top == t && ub->fip == j->kfip) {
                    jcc_l(j, in->op ^ 1u, ub->lab);
                    leave(j, in->imm, 0, 1);
                    return;
                }
            }
            if (lab >= 0) {
                jcc_l(j, in->op, lab);
            } else if (owes_tick(j, in->imm)) {
                int lf = lab_new(j);
                jcc_l(j, in->op ^ 1u, lf);
                leave(j, in->imm, 0, 0);
                lab_bind(j, lf);
            } else {
                eb(j, 0x0F); eb(j, 0x80u + in->op);
                link_rel(j, in->imm);
            }
            if (j->polled == 1) {
                /* the jrcxz of the test ahead needs its way out close by */
                leave(j, next, 0, 0);
                bind8(j, j->ahead_at);
                jmp_l(j, j->ahead_lab);
            } else {
                leave(j, next, 0, 1);
            }
        } else {
            /* a loop's jump back: that way falls through. Both ways test
             * for the poll, as every exit that took the step must. */
            int lf = lab_new(j);
            jcc_l(j, in->op ^ 1u, lf);
            leave(j, in->imm, 1, 0);
            lab_bind(j, lf);
            leave(j, next, 1, 1);
        }
        return;
    }
    if (in->fn == T->call[2]) {
        push_addr(j);
        fl_need(j);
        mov_mi(j, 4, GMEM(RDX), next);
        push_done(j);
        retire(j, real + take_acc(j), tick);
        exit_path(j, in->imm, tick);
        return;
    }
    if (in->fn == T->ret[2]) {
        guard(j, RSI, 4, GR);
        fl_need(j);
        mov_rm(j, 4, RAX, MX(RSI, R13, 0, j->spd));
        lea(j, 4, RSI, M(RSI, (int32_t)(4 + in->imm) + j->spd));
        j->spd = 0;
        exit_dyn(j, real + take_acc(j));
        return;
    }
    if (in->fn == T->jmp_rm[2][0] || in->fn == T->jmp_rm[2][1]) {
        if (in->mem && shadow_ok(j, in)) {
            emit_shadow_jmp(j, in, in, real + j->acc);
        } else if (!in->mem && pend < 0 && j->hf && j->cur > 0 && j->eacur == j->cur - 1 &&
                   j->b->insn[j->cur - 1].reg == in->rm && shadow_ok(j, &j->b->insn[j->cur - 1])) {
            /* mov reg, [table + index*4] and jmp reg: the same, and the
             * mov has left the slot's address in rdx */
            emit_shadow_jmp(j, in, NULL, real + j->acc);
        }
        if (in->mem) {
            ea(j, in);
            guard(j, RDX, 4, GR);
            fl_need(j);
            mov_rm(j, 4, RAX, GMEM(RDX));
        } else {
            fl_need(j);
            mov_rr(j, 4, RAX, G[in->rm]);
        }
        exit_dyn(j, real + take_acc(j));
        return;
    }
    if (in->fn == T->call_rm[2][0] || in->fn == T->call_rm[2][1]) {
        /* the target waits in eip while the flags are put back */
        int park = !j->fast || !j->hf;
        if (in->mem) {
            ea(j, in);
            guard(j, RDX, 4, GR);
            mov_rm(j, 4, RCX, GMEM(RDX));
        } else {
            mov_rr(j, 4, RCX, G[in->rm]);
        }
        if (park) mov_mr(j, 4, CPU(OFF(eip)), RCX);
        push_addr(j);
        fl_need(j);
        mov_mi(j, 4, GMEM(RDX), next);
        push_done(j);
        if (park) mov_rm(j, 4, RAX, CPU(OFF(eip)));
        else mov_rr(j, 4, RAX, RCX);
        exit_dyn(j, real + take_acc(j));
        return;
    }
    /* loop family: 0 loopne 1 loope 2 loop 3 jecxz */
    {
        int ecx = G[B32_ECX], l8, lnot = -1;
        fl_need(j);
        retire(j, real + take_acc(j), tick);
        if (in->op == 3) {
            mov_rr(j, 4, RCX, ecx);
            l8 = jecxz8(j, 0);
            exit_path(j, next, tick);
            bind8(j, l8);
            exit_path(j, in->imm, tick);
            return;
        }
        lea(j, 4, ecx, M(ecx, -1));
        mov_rr(j, 4, RCX, ecx);
        l8 = jecxz8(j, 0);
        if (in->op < 2) {
            lnot = lab_new(j);
            jcc_l(j, in->op == 1 ? 5u : 4u, lnot);      /* loope: jne ends it */
        }
        exit_path(j, in->imm, tick);
        bind8(j, l8);
        if (lnot >= 0) lab_bind(j, lnot);
        exit_path(j, next, tick);
    }
}

/* ---- block translation --------------------------------------------------- */

static void call_handler(jc *j, int i)
{
    mov_ri64(j, RAX, (uint64_t)(uintptr_t)&j->b->insn[i]);
    mov_ri64(j, RDX, (uint64_t)(uintptr_t)&j->b->insn[0]);
    call_cont(j, j->J->call_fn);
}

/* Record i (not the block's last) through its handler. call_fn comes back
 * with ZF set when the handler asked for a stop, which happens here, after
 * this record. */
static int str_handler(const b32_insn *in)
{
    int k, z;
    for (k = 0; k < 5; k++)
        for (z = 0; z < 3; z++)
            if (in->fn == T->strop[k][z]) return 1;
    return 0;
}

static void run_handler(jc *j, int i)
{
    stub *s;
    int nx;
    sp_flush(j);
    flush_acc(j);
    flush_fip(j);
    fl_spill(j);
    nx = str_handler(&j->b->insn[i]);
    if (nx) {
        /* a string instruction has no business with the x87: the guest's
         * state stays in the host's, as for a leaf of kind 2 */
        mov_ri64(j, RAX, (uint64_t)(uintptr_t)&j->b->insn[i]);
        mov_ri64(j, RDX, (uint64_t)(uintptr_t)&j->b->insn[0]);
        call_cont(j, j->J->call_fn_nx);
    } else {
        call_handler(j, i);
    }
    s = stub_new(j, ST_BAIL);
    s->i = i;
    jcc_l(j, 4, s->lab);
    j->hf = 0;
    j->sk = -1;
    j->mxk = 0;                    /* call_fn took them back */
    if (!nx) j->x87k = j->mm0 = 0;
}

/* leaves for the run loop after record i */
static void emit_bail(jc *j, int i)
{
    retire(j, (uint32_t)i + 1, 0);
    mov_ri(j, RAX, j->b->insn[i].addr + j->b->insn[i].len);
    jmp_a(j, j->J->exit_eip);
}

static void emit_stubs(jc *j)
{
    int k;
    for (k = 0; k < j->nstub; k++) {
        stub *s = &j->st[k];
        lab_bind(j, s->lab);
        j->b = s->b;
        switch (s->type) {
        case ST_SLOW: {
            /* x87 / mx: the handler took the guest's x87 / MXCSR back, and
             * the rest of the block expects them on the host; when they
             * can't go there, leave after this record */
            int bail = lab_new(j);
            r12_add(j, -s->unret);
            if (s->spill) spill_seq(j);
            if (s->spa) lea(j, 4, RSI, M(RSI, s->spa));
            if (s->fpend >= 0) store_fip(j, s->fpend);
            else if (s->fipa) mov_mi(j, 4, CPU(O_FPU(fip)), s->fipa);
            if (s->dpend) store_fdp(j, s->dbase, s->ddisp);
            call_handler(j, s->i);
            jcc_l(j, 4, bail);                   /* a stop was asked for */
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
            /* the flags as the code after the record expects them */
            if (s->remat || s->respill) call_cont(j, j->J->mat_dyn);
            if (s->respill) spill_seq(j);
            if (s->spb) lea(j, 4, RSI, M(RSI, -s->spb));
            r12_add(j, s->unret);
            jmp_l(j, s->back);
            lab_bind(j, bail);
            emit_bail(j, s->i);
            break;
        }
        case ST_SLOW_EXIT:
            r12_add(j, -s->unret);
            if (s->spill) spill_seq(j);
            if (s->spa) lea(j, 4, RSI, M(RSI, s->spa));
            if (s->fpend >= 0) store_fip(j, s->fpend);
            else if (s->fipa) mov_mi(j, 4, CPU(O_FPU(fip)), s->fipa);
            if (s->dpend) store_fdp(j, s->dbase, s->ddisp);
            call_handler(j, s->i);
            retire(j, j->b->real, 0);
            mov_rm(j, 4, RAX, CPU(OFF(eip)));
            jmp_a(j, j->J->exit_eip);
            break;
        case ST_BAIL:
            emit_bail(j, s->i);
            break;
        case ST_XCHK:
            mov_rr(j, 4, RAX, s->areg);
            alu_ri(j, 4, 4, RAX, 0xFFF);
            alu_ri(j, 4, 7, RAX, 0x1000u - (uint32_t)s->nbytes);
            jcc_l(j, 7, s->slow);                /* ja */
            jmp_l(j, s->back);
            break;
        case ST_MX: case ST_X87:
            if (s->spill) spill_seq(j);
            call_cont(j, s->type == ST_MX ? j->J->mx_load : j->J->x87_load);
            alu_mi(j, 1, 7, CPU(s->type == ST_MX ? OFF(jit_mx_live) : OFF(jit_x87_live)), 0);
            jcc_l(j, 4, s->slow);                /* still not loaded: handler */
            if (s->mx) {
                /* x87_load took the SSE state back, which the block has in use */
                call_cont(j, j->J->mx_load);
                alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
                jcc_l(j, 4, s->slow);
            }
            if (s->remat) {
                if (s->spill) emit_mat(j, B32_CC_LAHF);
                else if (s->sk >= 0) emit_mat(j, (unsigned)s->sk);
                else call_cont(j, j->J->mat_dyn);
            }
            jmp_l(j, s->back);
            break;
        case ST_LINK:
            mov_ri(j, RAX, s->target);
            eb(j, 0x48); eb(j, 0x8D); eb(j, 0x2D);               /* lea rbp, [the rel32] */
            e32(j, (uint32_t)(int32_t)(s->at - (pos(j) + 4)));
            jmp_a(j, j->J->link);
            break;
        case ST_POLL_AHEAD:
            /* the two records after this point are counted, and are not
             * done if this stops */
            r12_add(j, -retire_d(2, 0));
            if (s->fipa) mov_mi(j, 4, CPU(O_FPU(fip)), s->fipa);
            mov_ri(j, RAX, j->b->insn[s->i].addr);
            call_cont(j, j->J->poll);
            r12_add(j, retire_d(2, 0));
            jmp_l(j, s->back);
            break;
        default:   /* ST_POLL */
            if (s->fipa) mov_mi(j, 4, CPU(O_FPU(fip)), s->fipa);
            if (!s->dyn) mov_ri(j, RAX, s->target);
            call_cont(j, j->J->poll);
            jmp_l(j, s->back);
            break;
        }
    }
}

static void emit_body(jc *j, uint32_t jn)
{
    b32_block *b = j->b;
    uint32_t i, n = b->n;
    /* a block that ends in jcc counts its instructions before the record
     * ahead of the jcc, so that a cmp and the jcc stay next to each other */
    int early = jn == n && b->real == n && n >= 2 && b->insn[n - 1].fn == T->jcc;
    uint32_t acc0;
    j->hf = 1;
    j->fmem = 0;
    j->sk = -1;
    j->istart = -1;
    j->eacur = -1;
    j->notrap = 0;
    j->cur = -1;
    j->fpend = -1;
    j->kfip = 0;
    j->spd = 0;
    j->spkeep = 0;
    j->dpend = 0;
    j->mm0 = 0;
    j->retired = 0;
    j->off = 0;
    j->polled = 0;
    j->unret = 0;

    for (i = 0; i < jn && !j->full && !j->toomany; i++) {
        const b32_insn *in = &b->insn[i];
        j->cur = (int)i;
        j->gdir = 0;
        /* a record that is not the x87's may change the register fdp waits in */
        if (j->dpend && (in->two_byte || in->opcode < 0xD8 || in->opcode > 0xDF)) flush_fdp(j);
        j->slow[0] = j->slow[1] = -1;
        j->back = -1;
        j->term = i == n - 1 && (b->real == n || i >= b->real);
        j->spkeep = !j->term && sp_defer(j, in) && !(early && i == n - 2);
        if (!j->term && !j->spkeep) sp_flush(j);
        if (j->term) {
            emit_term(j, in);
        } else if (early && i == n - 2 && (term_tick(j, &b->insn[n - 1]) || !acc_ok(j))) {
            uint8_t *p0 = j->p;
            int hf = j->hf, fmem = j->fmem, sk = j->sk, fpend = j->fpend, dpend = j->dpend, mm0 = j->mm0;
            int nlab = j->nlab, nfix = j->nfix, nstub = j->nstub, nsite = j->nsite;
            int tick = term_tick(j, &b->insn[n - 1]), ok, at = -1, lab = -1;
            uint32_t fipin = j->fipin, kf = 0;
            acc0 = j->acc;
            j->rtick = tick; j->roff = j->off;
            /* A loop's jump back: the test for the poll goes here, ahead
             * of the compare, where a stop leaves the two records for
             * later; then the jcc itself can go to the loop's top. Not
             * when fip and fop of an x87 record would be stored here only
             * to be replaced by this record's, and not when the record
             * comes out too long for the jrcxz to reach past the jcc.
             */
            int ahead = tick && j->hf &&
                !((fpend >= 0 || dpend) && !in->two_byte && in->opcode >= 0xD8 && in->opcode <= 0xDF);
            for (;;) {
                int back = -1;
                j->unret = retire_d(b->real, tick);
                r12_add(j, j->unret + retire_d(take_acc(j), 0));
                if (ahead) {
                    stub *s;
                    if (fip_goes_on(j, &b->insn[n - 1])) kf = j->fpend >= 0 ? j->b->insn[j->fpend].addr : j->fipin;
                    else flush_fip(j);
                    s = stub_new(j, ST_POLL_AHEAD);
                    s->fipa = kf;
                    s->i = (int)i;
                    back = s->back = lab_new(j);
                    lab = s->lab;
                    O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);  /* movzx ecx, r12w */
                    at = jecxz8(j, 1);
                    lab_bind(j, back);
                }
                ok = emit_insn(j, in);
                if (ok && (!ahead || pos(j) - (at + 1) + 11 <= 127)) break;
                j->p = p0;
                j->acc = acc0;
                j->fpend = fpend; j->dpend = dpend; j->fipin = fipin; j->mm0 = mm0;
                j->hf = hf; j->fmem = fmem; j->sk = sk;
                j->nlab = nlab; j->nfix = nfix; j->nstub = nstub; j->nsite = nsite;
                j->slow[0] = j->slow[1] = -1;
                j->back = -1;
                j->istart = -1;
                j->unret = 0;
                if (!ok) break;
                ahead = 0;
            }
            if (ok) {
                j->retired = 1;
                if (ahead) { j->polled = 1; j->ahead_at = at; j->ahead_lab = lab; }
            } else {
                run_handler(j, (int)i);
            }
            j->unret = 0;
        } else if (!emit_insn(j, in)) {
            run_handler(j, (int)i);
        }
        if (j->back >= 0) {
            int v;
            for (v = 0; v < 2; v++) {
                stub *s;
                if (j->slow[v] < 0) continue;
                s = &j->st[j->slow[v]];
                s->remat = j->hf;
                s->respill = j->fmem && j->sk == (int)B32_CC_LAHF;
                s->x87 = j->x87k;
                s->mx = j->mxk;
                s->spb = j->spd;
            }
            lab_bind(j, j->back);
            /* the handler may have left another kind of lazy state */
            if (j->fmem && j->sk != (int)B32_CC_LAHF) j->sk = -1;
        }
    }
    j->cur = -1;
    j->spkeep = 0;
    sp_flush(j);
    if (jn < n) {
        flush_fip(j);
        fl_spill(j);
        /* the run loop executes the last record */
        retire(j, jn + take_acc(j), 0);
        mov_mi(j, 4, CPU(OFF(eip)), b->eip);
        mov_ri64(j, RAX, (uint64_t)(uintptr_t)&b->insn[jn]);
        jmp_a(j, j->J->exit);
    }
}

int b32_jit_compile(b32_cpu *c, b32_block *b)
{
    struct b32_jit *J = c->jit;
    jc *j;
    uint32_t n = b->n, jn = n;
    int k, ext;

    b->jit_tried = 1;
    if (!J) return 0;
    if (b->real == n && !term_inline(c, b, &b->insn[n - 1])) jn = n - 1;
    if (jn == 0) return 0;

    j = J->scratch;
    j->c = c; j->J = J;
    for (ext = J->units; ; ext = 0) {
        int u = 0, fell = 0;
        j->start = j->p = J->mem + J->used;
        j->end = J->mem + ARENA_SIZE;
        j->full = j->toomany = 0;
        j->nlab = j->nfix = j->nstub = 0;
        j->nsite = 0;
        j->fast = J->fast;
        j->ext = ext;
        j->nub = 1;
        j->ub[0].b = b;
        j->ub[0].lab = lab_new(j);
        j->ub[0].x87k = j->ub[0].mxk = 0;
        j->ub[0].done = 0;
        j->ub[0].acc = 0;
        j->ub[0].gen = j->ub[0].top = 0;
        j->ub[0].fip = 0;
        /* the blocks of the unit: the one a block ends at first, then
         * those that are jumped to */
        while (u >= 0 && !j->full && !j->toomany) {
            unit_blk *ub = &j->ub[u];
            b32_block *ubk = ub->b;
            uint32_t bn = ub == j->ub ? jn : ubk->real == ubk->n && !term_inline(c, ubk, &ubk->insn[ubk->n - 1]) ? ubk->n - 1 : ubk->n;
            ub->done = 1;
            /* not reached from the code before it: free to start on a boundary */
            if (u && !fell) while (pos(j) & 15) eb(j, 0xCC);
            lab_bind(j, ub->lab);
            j->b = ubk;
            j->x87k = ub->x87k;
            j->mxk = ub->mxk;
            j->acc = ub->acc;
            j->gen = ub->gen;
            j->top = ub->top;
            j->fipin = ub->fip;
            j->nextu = -1;
            emit_body(j, bn);
            u = j->nextu;
            fell = u >= 0;
            if (u < 0)
                for (u = 0; u < j->nub && j->ub[u].done; u++) {}
            if (u == j->nub) u = -1;
        }
        j->cur = -1;
        emit_stubs(j);
        j->b = b;
        if (j->full) return -1;
        if (!j->toomany) break;
        if (!ext) return 0;     /* once more, the block alone */
    }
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
    for (k = 1; k < j->nub; k++) {
        unit_blk *ub = &j->ub[k];
        if (ub->x87k || ub->mxk || ub->gen || ub->fip || ub->b->jit || !ub->done || j->lab[ub->lab] < 0) continue;
        if (ub->b->real == ub->b->n && ub->b->n == 1 && !term_inline(c, ub->b, &ub->b->insn[0])) continue;
        ub->b->jit = j->start + j->lab[ub->lab];
        ub->b->jit_tried = 1;
        c->stats.blocks_jitted++;
    }
    /* Blocks start on a cache line. With 16-byte alignment the integer
     * benchmark ran between 9.7 and 14.3 ms depending on where its loops
     * happened to fall; with 64 it does not vary. */
    J->used = ((size_t)(j->p - J->mem) + 63) & ~(size_t)63;
    c->stats.blocks_jitted++;
    return 1;
}

/* ---- shared routines ----------------------------------------------------- */

/* Takes the guest's xmm registers back from the host's and puts the
 * host's MXCSR back, keeping the flags guest code raised. Uses rcx. */
static void mx_sync(jc *j)
{
    int skip = lab_new(j), k;
    alu_mi(j, 1, 7, CPU(OFF(jit_mx_live)), 0);
    jcc_l(j, 4, skip);
    { mop m = CPU(OFF(jit_mx_tmp)); O(j, 4, 0x0FAE, 2, 3, -1, &m, 0); }    /* stmxcsr */
    mov_rm(j, 4, RCX, CPU(OFF(jit_mx_tmp)));
    alu_ri(j, 4, 4, RCX, 0x3F);
    { mop m = CPU(OFF(mxcsr)); O(j, 4, 0x09, 1, RCX, -1, &m, 0); }         /* or [mxcsr], ecx */
    { mop m = CPU(OFF(jit_host_mx)); O(j, 4, 0x0FAE, 2, 2, -1, &m, 0); }   /* ldmxcsr */
    for (k = 0; k < 8; k++) movups_st(j, XM(k), k);
#if defined(_WIN32)
    movups_ld(j, 6, CPU(OFF(jit_host_xmm)));                               /* callee-saved there */
    movups_ld(j, 7, CPU(OFF(jit_host_xmm) + 16));
#endif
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
    int skip = lab_new(j), whole = lab_new(j);
    alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
    jcc_l(j, 4, skip);
    alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 2);
    jcc_l(j, 5, whole);
    /* inside call_fn_fp: the guest's control, status and tag words first */
    { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xD9, 1, 4, -1, &m, 0); }   /* fldenv */
    lab_bind(j, whole);
    { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xDD, 1, 6, -1, &m, 0); }   /* fnsave */
    { mop m = CPU(OFF(jit_host_fcw)); O(j, 4, 0xD9, 1, 5, -1, &m, 0); }  /* fldcw */
    mov_mi(j, 1, CPU(OFF(jit_x87_live)), 0);
    call_img(j, (const void *)b32_x87_from_image);
    lab_bind(j, skip);
}

/* stats.instructions = the count at entry + the instructions r12 has
 * counted since. Uses rcx and the host flags. */
static void count_out(jc *j)
{
    mov_rr(j, 8, RCX, R12);
    shift_ri(j, 8, 5, RCX, 16);
    alu_rm(j, 8, 0, RCX, CPU(OFF(jit_base)));
    mov_mr(j, 8, CPU(O_ICOUNT), RCX);
}

static void gen_shared(jc *j, struct b32_jit *J)
{
    int k, ltab, leager, lstart, lstop, llink2, laim;
    uint8_t *mat[36];

    j->nlab = j->nfix = 0;
    lstart = lab_new(j);
    llink2 = lab_new(j);
    laim = lab_new(j);

    /* enter(c, code): the prolog the Windows unwind data describes */
    J->enter = j->p;
    eb(j, 0x53); eb(j, 0x55); eb(j, 0x56); eb(j, 0x57);          /* push rbx rbp rsi rdi */
    eb(j, 0x41); eb(j, 0x54); eb(j, 0x41); eb(j, 0x55);          /* push r12 r13 */
    eb(j, 0x41); eb(j, 0x56); eb(j, 0x41); eb(j, 0x57);          /* push r14 r15 */
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xEC); eb(j, 0x28);          /* sub rsp, 40  */
    mov_rr(j, 8, RBX, ARG1);
    mov_rr(j, 8, RDX, ARG2);
    mov_rm(j, 8, RAX, CPU(O_ICOUNT));
    mov_mr(j, 8, CPU(OFF(jit_base)), RAX);
    mov_ri(j, R12, 1);                                           /* nothing counted; poll first */
    mov_rm(j, 8, R13, CPU(OFF(jit_mbase)));
    reload(j);
    mov_mi(j, 1, CPU(OFF(jit_mx_live)), 0);
    mov_mi(j, 1, CPU(OFF(jit_x87_live)), 0);
    jmp_l(j, lstart);

    /* exit: rax is the return value; the flags are in the lazy state */
    J->exit = j->p;
    spill(j);
    count_out(j);
    mx_sync(j);
    mov_rr(j, 8, RBP, RAX);
    x87_sync(j);
    mov_rr(j, 8, RAX, RBP);
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xC4); eb(j, 0x28);          /* add rsp, 40 */
    eb(j, 0x41); eb(j, 0x5F); eb(j, 0x41); eb(j, 0x5E);          /* pop r15 r14 */
    eb(j, 0x41); eb(j, 0x5D); eb(j, 0x41); eb(j, 0x5C);          /* pop r13 r12 */
    eb(j, 0x5F); eb(j, 0x5E); eb(j, 0x5D); eb(j, 0x5B);          /* pop rdi rsi rbp rbx */
    eb(j, 0xC3);

    /* exit_eip_hf: eax is the next eip, the flags are in the host's */
    J->exit_eip_hf = j->p;
    mov_rr(j, 4, RDX, RAX);
    spill_seq(j);
    mov_rr(j, 4, RAX, RDX);
    /* exit_eip: eax is the next eip, the flags are in the lazy state */
    J->exit_eip = j->p;
    mov_mr(j, 4, CPU(OFF(eip)), RAX);
    alu_rr(j, 4, 6, RAX, RAX);
    jmp_a(j, J->exit);

    /* dyn2: eax is the next eip, which is not in its slot of the eip
     * table: looks in its slot of the second table, where b32_jit_run puts
     * a block that found its first slot taken. Keeps the host flags. */
    J->dyn2 = j->p;
    tab2_index(j);
    lea_tab(j);
    mov_rm(j, 4, RCX, MX(RDX, RBP, 2, (int32_t)(TAB_SIZE * 12)));
    lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
    eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                           /* jecxz: found */
    jmp_a(j, J->exit_eip_hf);
    jmp_m(j, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 16)));

    /* shadow_miss: a jump through the shadow met a slot that is not filled.
     * rbp is the guest address of the table's slot, whose page is readable
     * while it has a shadow. Finds the block as exit_dyn and dyn2 do and
     * puts its code in the slot. Keeps the host flags. */
    if (J->shadow) {
        int l1, l2;
        J->shadow_miss = j->p;
        mov_rm(j, 4, RAX, MX(R13, RBP, 0, 0));
        mov_ri64(j, RDX, (uint64_t)(uintptr_t)J->shadow);
        lea(j, 8, RDX, MX(RDX, RBP, 1, 0));
        mov_mr(j, 8, CPU(OFF(jit_sh_slot)), RDX);
        O(j, 4, 0x0FB7, 2, RBP, RAX, NULL, 0);                    /* movzx ebp, ax */
        lea_tab(j);
        mov_rm(j, 4, RCX, MX(RDX, RBP, 2, 0));
        lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
        l1 = jecxz8(j, 0);
        tab2_index(j);
        mov_rm(j, 4, RCX, MX(RDX, RBP, 2, (int32_t)(TAB_SIZE * 12)));
        lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
        eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                       /* jecxz: found */
        jmp_a(j, J->exit_eip_hf);
        mov_rm(j, 8, RCX, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 16)));
        eb(j, 0xEB); eb(j, 0); l2 = pos(j) - 1;
        bind8(j, l1);
        mov_rm(j, 8, RCX, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 4)));
        bind8(j, l2);
        mov_rm(j, 8, RDX, CPU(OFF(jit_sh_slot)));
        mov_mr(j, 8, M(RDX, 0), RCX);
        jmp_r(j, RCX);
    }

    /* emap_miss: a jump through the eip map met a slot that is not filled.
     * eax is the eip. Finds the block as dyn2 does and puts its code in
     * the slot. Keeps the host flags. */
    if (J->emap) {
        int l1, l2;
        J->emap_miss = j->p;
        O(j, 4, 0x0FB7, 2, RBP, RAX, NULL, 0);                    /* movzx ebp, ax */
        lea_tab(j);
        mov_rm(j, 4, RCX, MX(RDX, RBP, 2, 0));
        lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
        l1 = jecxz8(j, 0);
        tab2_index(j);
        mov_rm(j, 4, RCX, MX(RDX, RBP, 2, (int32_t)(TAB_SIZE * 12)));
        lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
        eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                       /* jecxz: found */
        jmp_a(j, J->exit_eip_hf);
        mov_rm(j, 8, RCX, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 16)));
        eb(j, 0xEB); eb(j, 0); l2 = pos(j) - 1;
        bind8(j, l1);
        mov_rm(j, 8, RCX, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 4)));
        bind8(j, l2);
        mov_ri64(j, RDX, (uint64_t)(uintptr_t)J->emap);
        mov_mr(j, 8, MX(RDX, RAX, 3, 0), RCX);
        jmp_r(j, RCX);
    }

    /* link: eax is the next eip, rbp the rel32 of the jump that came here
     * through its stub. Keeps the host flags. */
    J->link = j->p;
    movzx_rr(j, RCX, RAX, 2);
    lea_tab(j);
    mov_rm(j, 4, RCX, MX(RDX, RCX, 2, 0));
    lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
    eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                           /* jecxz: found */
    jmp_l(j, llink2);
    movzx_rr(j, RCX, RAX, 2);
    mov_rm(j, 8, RDX, MX(RDX, RCX, 3, (int32_t)(TAB_SIZE * 4)));
    lab_bind(j, laim);
    unary_r(j, 8, 2, RBP);                                        /* not rbp */
    lea(j, 8, RCX, MX(RDX, RBP, 0, -3));                          /* code - (rel32 + 4) */
    unary_r(j, 8, 2, RBP);
    mov_mr(j, 4, M(RBP, 0), RCX);                                 /* aim the jump */
    jmp_r(j, RDX);
    lab_bind(j, llink2);                                          /* the second table */
    mov_mr(j, 8, CPU(OFF(cur)), RBP);                             /* rbp is needed */
    tab2_index(j);
    mov_rm(j, 4, RCX, MX(RDX, RBP, 2, (int32_t)(TAB_SIZE * 12)));
    lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
    eb(j, 0x67); eb(j, 0xE3); eb(j, 5);
    jmp_a(j, J->exit_eip_hf);
    mov_rm(j, 8, RDX, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 16)));
    mov_rm(j, 8, RBP, CPU(OFF(cur)));
    jmp_l(j, laim);

    /* call_fn: rax = record, rdx = first record of its block, rbp = where
     * to continue. Runs the record's handler with the guest registers in
     * the b32_cpu and the flags in the lazy state. Comes back with ZF set
     * when the handler asked for a stop (a write to translated code,
     * b32_cpu_stop). */
    /* call_fn_nx: the same for a host function that leaves the x87 alone
     * (a leaf of kind 2): the guest's x87 state stays in the host's x87.
     * Should the function fault, b32_jit_sync takes it back. */
    /* call_fn_fp: the same for a host function whose only business with
     * the x87 is the float it returns (a leaf of kind 3; push_st0 in
     * bridge.c). When the guest's register stack is empty, as it is at
     * nearly every call, the function gets the x87 as it is, with the
     * host's control word; the guest's control, status and tag words wait
     * in the image meanwhile (jit_x87_live = 2) and come back after it,
     * and its result is pushed here. That is fnstenv and fldenv in place
     * of fnsave, frstor and the conversions both ways. */
    /* call_fn_fd: for one of those whose host side never uses the x87 at
     * all (a leaf of kind 4): nothing is saved, and the result is pushed
     * here as well. */
    for (k = 0; k < 4; k++) {
        int called = lab_new(j), done = lab_new(j);
        if (k == 3) J->call_fn_fd = j->p;
        else if (k == 2) J->call_fn_fp = j->p;
        else if (k) J->call_fn_nx = j->p;
        else J->call_fn = j->p;
        spill(j);
        mov_mr(j, 8, CPU(OFF(cur)), RAX);
        mov_mr(j, 8, CPU(OFF(cur_first)), RDX);
        count_out(j);                                             /* the count, for a fault */
        mx_sync(j);
        if (!k) x87_sync(j);
        if (k == 2) {
            int park = lab_new(j);
            alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 0);
            jcc_l(j, 4, called);
            { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xD9, 1, 6, -1, &m, 0); }    /* fnstenv */
            alu_mi(j, 2, 7, CPU(OFF(jit_x87_img) + 8), 0xFFFF);                   /* every register empty? */
            jcc_l(j, 4, park);
            x87_sync(j);
            jmp_l(j, called);
            lab_bind(j, park);
            { mop m = CPU(OFF(jit_host_fcw)); O(j, 4, 0xD9, 1, 5, -1, &m, 0); }   /* fldcw */
            mov_mi(j, 1, CPU(OFF(jit_x87_live)), 2);
        }
        lab_bind(j, called);
        if (k == 1) {
            /* a handler that faults leaves with longjmp, which on Windows
             * loads the control word setjmp saw: sync_c puts this one back */
            { mop m = CPU(OFF(jit_nx_fcw)); O(j, 4, 0xD9, 1, 7, -1, &m, 0); }     /* fnstcw */
            mov_mi(j, 1, CPU(OFF(jit_nx)), 1);
        }
        if (k == 3) mov_mi(j, 1, CPU(OFF(jit_fdir)), 1);
        mov_rm(j, 8, RAX, CPU(OFF(cur)));
        mov_rr(j, 8, ARG1, RBX);
        mov_rr(j, 8, ARG2, RAX);
        call_m(j, M(RAX, 0));                                     /* call [rax]: fn */
        if (k == 1) mov_mi(j, 1, CPU(OFF(jit_nx)), 0);
        if (k == 3) {
            mov_mi(j, 1, CPU(OFF(jit_fdir)), 0);
            alu_mi(j, 1, 7, CPU(OFF(jit_fret_set)), 0);
            jcc_l(j, 4, done);
            mov_mi(j, 1, CPU(OFF(jit_fret_set)), 0);
            { mop m = CPU(OFF(jit_fret)); O(j, 4, 0xDB, 1, 5, -1, &m, 0); }       /* fld m80 */
        }
        if (k == 2) {
            alu_mi(j, 1, 7, CPU(OFF(jit_x87_live)), 2);
            jcc_l(j, 5, done);
            { mop m = CPU(OFF(jit_x87_img)); O(j, 4, 0xD9, 1, 4, -1, &m, 0); }    /* fldenv */
            mov_mi(j, 1, CPU(OFF(jit_x87_live)), 1);
            alu_mi(j, 1, 7, CPU(OFF(jit_fret_set)), 0);
            jcc_l(j, 4, done);
            mov_mi(j, 1, CPU(OFF(jit_fret_set)), 0);
            { mop m = CPU(OFF(jit_fret)); O(j, 4, 0xDB, 1, 5, -1, &m, 0); }       /* fld m80 */
        }
        lab_bind(j, done);
        reload(j);
        alu_mi(j, 8, 7, CPU(OFF(jit_limit)), 0);
        jmp_r(j, RBP);
    }

    /* call_fn_dir: the same again for a call bridge function translated
     * code calls itself (b32_bridge_direct; a leaf of kind 2). ecx is its
     * HLE index; the caller has put the arguments in jit_args and the
     * address after the trap in eip. The guest registers are in the
     * b32_cpu meanwhile, which leaves r14 and r15 free. */
    J->call_fn_dir = j->p;
    {
        int nores = lab_new(j);
        spill(j);
        mov_mr(j, 8, CPU(OFF(cur)), RAX);
        mov_mr(j, 8, CPU(OFF(cur_first)), RDX);
        mov_rm(j, 4, R14, CPU(OFF(hle_cur)));
        mov_mr(j, 4, CPU(OFF(hle_cur)), RCX);
        eb(j, 0x4C); eb(j, 0x6B); eb(j, 0xF9); eb(j, (uint8_t)sizeof(struct b32_hle_entry));   /* imul r15, rcx, size */
        alu_rm(j, 8, 0, R15, CPU(OFF(hle)));
        count_out(j);
        mx_sync(j);
        mov_mi(j, 8, CPU(OFF(jit_ret)), 0);
        mov_rm(j, 8, ARG1, M(R15, (int32_t)offsetof(struct b32_hle_entry, dp)));
        mov_rm(j, 8, ARG2, M(R15, (int32_t)offsetof(struct b32_hle_entry, duser)));
        lea(j, 8, ARG3, CPU(OFF(jit_args)));
        lea(j, 8, ARG4, CPU(OFF(jit_ret)));
        call_m(j, M(R15, (int32_t)offsetof(struct b32_hle_entry, dfn)));
        mov_mr(j, 4, CPU(OFF(hle_cur)), R14);
        { mop m = M(R15, (int32_t)offsetof(struct b32_hle_entry, dvoid)); alu_mi(j, 1, 7, m, 0); }
        jcc_l(j, 5, nores);
        mov_rm(j, 4, RAX, CPU(OFF(jit_ret)));
        mov_mr(j, 4, CPU(O_R(B32_EAX)), RAX);
        lab_bind(j, nores);
        reload(j);
        alu_mi(j, 8, 7, CPU(OFF(jit_limit)), 0);
        jmp_r(j, RBP);
    }

    /* sync_c(c): a C function, for b32_jit_sync */
    J->sync_c = j->p;
    eb(j, 0x53);                                                  /* push rbx */
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xEC); eb(j, 0x20);           /* sub rsp, 32 */
    mov_rr(j, 8, RBX, ARG1);
    {
        int no = lab_new(j);
        alu_mi(j, 1, 7, CPU(OFF(jit_nx)), 0);
        jcc_l(j, 4, no);
        mov_mi(j, 1, CPU(OFF(jit_nx)), 0);
        { mop m = CPU(OFF(jit_nx_fcw)); O(j, 4, 0xD9, 1, 5, -1, &m, 0); }         /* fldcw */
        lab_bind(j, no);
    }
    mx_sync(j);
    x87_sync(j);
    eb(j, 0x48); eb(j, 0x83); eb(j, 0xC4); eb(j, 0x20);           /* add rsp, 32 */
    eb(j, 0x5B);                                                  /* pop rbx */
    eb(j, 0xC3);

    /* mx_load: gives the host the guest's MXCSR and xmm registers when
     * the guest masks every exception */
    J->mx_load = j->p;
    {
        int out = lab_new(j), x;
        mov_rm(j, 4, RAX, CPU(OFF(mxcsr)));
        alu_ri(j, 4, 4, RAX, 0x1F80);
        alu_ri(j, 4, 7, RAX, 0x1F80);
        jcc_l(j, 5, out);
        { mop m = CPU(OFF(jit_host_mx)); O(j, 4, 0x0FAE, 2, 3, -1, &m, 0); }   /* stmxcsr */
        { mop m = CPU(OFF(mxcsr)); O(j, 4, 0x0FAE, 2, 2, -1, &m, 0); }         /* ldmxcsr */
#if defined(_WIN32)
        movups_st(j, CPU(OFF(jit_host_xmm)), 6);
        movups_st(j, CPU(OFF(jit_host_xmm) + 16), 7);
#endif
        for (x = 0; x < 8; x++) movups_ld(j, x, XM(x));
        mov_mi(j, 1, CPU(OFF(jit_mx_live)), 1);
        lab_bind(j, out);
        jmp_r(j, RBP);
    }

    /* x87_load: gives the host's x87 the guest's state when the guest
     * masks every exception and none is pending */
    J->x87_load = j->p;
    {
        int out = lab_new(j);
        mx_sync(j);                           /* C code may use xmm registers */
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

    /* mat_dyn: host flags from the lazy state, by cc_op at run time. Uses
     * rax and rcx. */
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

    /* the end of enter: the flags go to the host's, then the block at rdx */
    lab_bind(j, lstart);
    call_cont(j, J->mat_dyn);
    jmp_r(j, RDX);

    /* poll: eax is the next eip, rbp where to continue; the flags are in
     * the host's and stay there. r12's low 16 bits have counted down to 0:
     * stops host code when the budget is used up or a stop was asked for
     * (jit_limit = 0), and otherwise sets up the next countdown, shorter
     * as the budget's end comes near. */
    J->poll = j->p;
    lstop = lab_new(j);
    mov_mr(j, 4, CPU(OFF(eip)), RAX);
    setcc_r(j, 0, RAX);                                           /* seto al */
    eb(j, 0x9F);                                                  /* lahf    */
    mov_rr(j, 8, RCX, R12);
    shift_ri(j, 8, 5, RCX, 16);
    alu_rm(j, 8, 0, RCX, CPU(OFF(jit_base)));                     /* the count */
    mov_rm(j, 8, RDX, CPU(OFF(jit_limit)));
    alu_rr(j, 8, 5, RDX, RCX);                                    /* what is left */
    jcc_l(j, 6, lstop);                                           /* jbe */
    shift_ri(j, 8, 5, RDX, 7);
    mov_ri(j, RCX, 0xFFFF);
    alu_rr(j, 8, 7, RDX, RCX);
    cmov_rr(j, 8, 7, RDX, RCX);                                   /* cmova */
    alu_ri(j, 8, 7, RDX, 1);
    alu_ri(j, 8, 2, RDX, 0);                                      /* at least 1 */
    mov_rr(j, 2, R12, RDX);                                       /* mov r12w, dx */
    alu_ri(j, 1, 0, RAX, 0x7F);                                   /* the flags again */
    eb(j, 0x9E);
    mov_rm(j, 4, RAX, CPU(OFF(eip)));
    jmp_r(j, RBP);
    lab_bind(j, lstop);
    mov_mr(j, 4, CPU(OFF(cc_res)), RAX);
    mov_mi(j, 4, CPU(OFF(cc_op)), B32_CC_LAHF);
    alu_rr(j, 4, 6, RAX, RAX);
    jmp_a(j, J->exit);

    /* hle_go: rax is the record of a host function's trap, the last of its
     * block, whose other instructions are counted; the flags are in the
     * lazy state. Runs the function, then goes on at the eip it left,
     * through the eip table. The function may have run guest code (which
     * counts for itself, from a base of its own) and may have dropped all
     * translated code, so nothing here goes back to the block; whatever
     * the run loop would look at between blocks sends control to it. */
    /* hle_go_fp: the same for a call bridge function that may be called
     * with the x87 parked (b32_hle_entry.park) */
    for (k = 0; k < 2; k++) {
        if (k) J->hle_go_fp = j->p; else J->hle_go = j->p;
        {
        int stop = lab_new(j), l8;
        mov_rr(j, 8, RDX, RAX);
        call_cont(j, k ? J->call_fn_fp : J->call_fn);                             /* ZF: a stop was asked for */
        mov_rm(j, 8, RAX, CPU(O_ICOUNT));
        lea(j, 8, RAX, M(RAX, 1));                                /* and the trap itself */
        mov_mr(j, 8, CPU(OFF(jit_base)), RAX);
        O(j, 4, 0x0FB7, 2, R12, R12, NULL, 0);                    /* movzx r12d, r12w: count from here */
        jcc_l(j, 4, stop);
        alu_mi(j, 4, 7, CPU(OFF(exit) + (int32_t)offsetof(b32_exit_info, reason)), 0);
        jcc_l(j, 5, stop);
        alu_mi(j, 1, 7, CPU(OFF(flush_req)), 0);
        jcc_l(j, 5, stop);
        alu_mi(j, 1, 7, CPU(OFF(jit_off)), 0);
        jcc_l(j, 5, stop);
        mov_rm(j, 4, RAX, CPU(OFF(code_gen)));
        mov_rm(j, 8, RCX, CPU(OFF(mem)));
        alu_rm(j, 4, 7, RAX, M(RCX, (int32_t)offsetof(struct b32_mem, code_gen)));
        jcc_l(j, 5, stop);
        lea(j, 8, R12, M(R12, -1));                               /* a step toward the poll */
        O(j, 4, 0x0FB7, 2, RCX, R12, NULL, 0);
        l8 = jecxz8(j, 1);                                        /* the run loop polls */
        call_cont(j, J->mat_dyn);
        mov_rm(j, 4, RAX, CPU(OFF(eip)));
        O(j, 4, 0x0FB7, 2, RBP, RAX, NULL, 0);                    /* movzx ebp, ax */
        lea_tab(j);
        mov_rm(j, 4, RCX, MX(RDX, RBP, 2, 0));
        lea(j, 4, RCX, MX(RCX, RAX, 0, 1));
        eb(j, 0x67); eb(j, 0xE3); eb(j, 5);                       /* jecxz: found */
        jmp_a(j, J->dyn2);
        jmp_m(j, MX(RDX, RBP, 3, (int32_t)(TAB_SIZE * 4)));
        bind8(j, l8);
        lab_bind(j, stop);
        alu_rr(j, 4, 6, RAX, RAX);
        jmp_a(j, J->exit);
        }
    }

    for (k = 0; k < j->nfix; k++) {
        int at = j->fix[k].at, to = j->lab[j->fix[k].lab];
        uint32_t rel = (uint32_t)(int32_t)(to - (at + 4));
        memcpy(j->start + at, &rel, 4);
    }
    j->nlab = j->nfix = 0;
}

/* ---- host faults in translated code -------------------------------------- */

#if B32_JIT_TRAPS

#define MAX_ARENAS 256
/* Every arena whose code runs with fast memory. A JIT's own entry and trap
 * table change only on the thread that runs its code, which is the thread
 * a fault in that code arrives on. Entries come and go under arenas_lock
 * (each thread of a guest has a CPU and so a JIT of its own); the fault
 * handler reads without it. */
static b32_hlock arenas_lock = B32_HLOCK_INIT;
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
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    /* a page the guest may not touch, or an SSE operand that is not aligned */
    if (code == EXCEPTION_ACCESS_VIOLATION || code == EXCEPTION_IN_PAGE_ERROR ||
        code == EXCEPTION_DATATYPE_MISALIGNMENT || code == EXCEPTION_GUARD_PAGE) {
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
    int i, got = -1;
    b32_hlock_lock(&arenas_lock);
    if (traps_install()) {
        for (i = 0; i < MAX_ARENAS; i++) {
            if (arenas[i].lo) continue;
            arenas[i].J = J;
            arenas[i].lo = (uintptr_t)J->mem;
            got = i;
            break;
        }
    }
    b32_hlock_unlock(&arenas_lock);
    return got;
}
static void arena_remove(int slot)
{
    if (slot < 0) return;
    b32_hlock_lock(&arenas_lock);
    arenas[slot].lo = 0;
    arenas[slot].J = NULL;
    b32_hlock_unlock(&arenas_lock);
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

/* ---- the shadow of the jump tables ---------------------------------------- */


static void smap_reserve(smap *m, size_t size, size_t per)
{
    memset(m, 0, sizeof *m);
    m->size = size;
    m->per = per;
#if defined(_WIN32)
    m->base = (uint8_t *)VirtualAlloc(NULL, size, MEM_RESERVE, PAGE_NOACCESS);
#else
    {
        void *p = mmap(NULL, size, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
        m->base = p == MAP_FAILED ? NULL : (uint8_t *)p;
    }
#endif
}
static void smap_release(smap *m)
{
    free(m->page);
    m->page = NULL;
    if (!m->base) return;
#if defined(_WIN32)
    VirtualFree(m->base, 0, MEM_RELEASE);
#else
    munmap(m->base, m->size);
#endif
    m->base = NULL;
}
static int smap_commit(smap *m, uint32_t page, const uint8_t *miss)
{
    uint8_t *p = m->base + (size_t)page * m->per;
    size_t i;
    if (m->n == m->cap) {
        size_t cap = m->cap ? m->cap * 2 : 64;
        uint32_t *t = (uint32_t *)realloc(m->page, cap * sizeof *t);
        if (!t) return 0;
        m->page = t;
        m->cap = cap;
    }
#if defined(_WIN32)
    if (!VirtualAlloc(p, m->per, MEM_COMMIT, PAGE_READWRITE)) return 0;
#else
    if (mprotect(p, m->per, PROT_READ | PROT_WRITE) != 0) return 0;
#endif
    for (i = 0; i < m->per; i += 8) memcpy(p + i, &miss, 8);
    m->page[m->n++] = page;
    return 1;
}
static void smap_clear(smap *m)
{
    size_t i;
    for (i = 0; i < m->n; i++) {
        uint8_t *p = m->base + (size_t)m->page[i] * m->per;
#if defined(_WIN32)
        VirtualFree(p, m->per, MEM_DECOMMIT);
#else
        if (mmap(p, m->per, PROT_NONE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE | MAP_FIXED, -1, 0) == MAP_FAILED)
            mprotect(p, m->per, PROT_NONE);
#endif
    }
    m->n = 0;
}

/* A jump found no shadow at the guest address c->jit_sh_ea: the page gets
 * one if it may, and else the jump (whose jrcxz is at c->jit_sh_site)
 * stops trying. */
static void shadow_request(b32_cpu *c)
{
    struct b32_jit *J = c->jit;
    uint8_t *site = c->jit_sh_site;
    uint32_t page = c->jit_sh_ea >> 12;
    c->jit_sh_site = NULL;
    if ((c->mem->pflags[page] & (B32_PF_MAPPED | B32_PF_R | B32_PF_W)) == (B32_PF_MAPPED | B32_PF_R) &&
        smap_commit(&J->sh, page, J->shadow_miss)) {
        b32_mem_code_built(c->mem, page);
        return;
    }
    if (site >= J->mem && site < J->mem + ARENA_SIZE && *site == 0xE3) *site = 0xEB;
}

/* no eip in any slot: slot i holds ~eip, and eip's low bits are i */
static void tab_clear(struct b32_jit *J)
{
    uint32_t i;
    int t;
    for (t = 0; t < 2; t++) {
        uint8_t *tab = J->tab + (size_t)t * 12 * TAB_SIZE;
        for (i = 0; i < TAB_SIZE; i++) {
            /* an eip that is in neither slot i */
            uint32_t e = i ^ 1u, ne;
            while (tab2_slot(e) == i) e += 0x10000u;
            ne = ~e;
            memcpy(tab + 4 * (size_t)i, &ne, 4);
        }
        memset(tab + 4 * (size_t)TAB_SIZE, 0, 8 * (size_t)TAB_SIZE);
    }
}

static void slot_get(const uint8_t *tab, size_t i, uint32_t *eip, void **code)
{
    uint32_t ne;
    memcpy(&ne, tab + 4 * i, 4);
    memcpy(code, tab + 4 * (size_t)TAB_SIZE + 8 * i, sizeof *code);
    *eip = ~ne;
}
static void slot_set(uint8_t *tab, size_t i, uint32_t eip, void *code)
{
    uint32_t ne = ~eip;
    memcpy(tab + 4 * i, &ne, 4);
    memcpy(tab + 4 * (size_t)TAB_SIZE + 8 * i, &code, sizeof code);
}
/* Enters a block in the eip table: in its slot of the first table, whose
 * occupant, if another block, moves to its own slot of the second. */
static void tab_put(struct b32_jit *J, uint32_t eip, void *code)
{
    uint8_t *t2 = J->tab + 12 * (size_t)TAB_SIZE;
    size_t i = eip & (TAB_SIZE - 1);
    uint32_t old;
    void *oc;
    slot_get(J->tab, i, &old, &oc);
    if (oc && old != eip) slot_set(t2, tab2_slot(old), old, oc);
    slot_set(J->tab, i, eip, code);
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
    J->mem = (uint8_t *)code_alloc(ARENA_SIZE);
    if (!J->scratch || !J->mem) {
        if (J->mem) code_free(J->mem, ARENA_SIZE);
        free(J->scratch);
        free(J);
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
    {
        /* BRIDGE32_JIT_SHADOW=0: jump tables through the eip table, as other indirect jumps */
        const char *env = getenv("BRIDGE32_JIT_SHADOW");
        if (J->fast && !(env && env[0] == '0')) smap_reserve(&J->sh, (size_t)1 << 33, 2 * B32_PAGE_SIZE);
        J->shadow = J->sh.base;
        /* BRIDGE32_JIT_EIPMAP=0: rets and indirect jumps through the eip table */
        env = getenv("BRIDGE32_JIT_EIPMAP");
        if (J->fast && !(env && env[0] == '0')) smap_reserve(&J->em, (size_t)1 << 35, B32_PAGE_SIZE);
        J->emap = J->em.base;
        env = getenv("BRIDGE32_JIT_UNITS");
        J->units = !(env && env[0] == '0');
    }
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
    J->tab = (uint8_t *)(((uintptr_t)j->p + 63) & ~(uintptr_t)63);
    j->p = J->tab + 24 * (size_t)TAB_SIZE;
    gen_shared(j, J);
    J->used = J->base_used = ((size_t)(j->p - J->mem) + 63) & ~(size_t)63;
#if defined(_WIN32)
    J->rf.BeginAddress = (DWORD)(J->enter - J->mem);
    J->rf.EndAddress = (DWORD)ARENA_SIZE;
    J->rf.UnwindData = 0;
    J->rf_added = RtlAddFunctionTable(&J->rf, 1, (DWORD64)(uintptr_t)J->mem) ? 1 : 0;
    if (!J->rf_added) {
        arena_remove(J->slot);
        smap_release(&J->sh);
        smap_release(&J->em);
        code_free(J->mem, ARENA_SIZE);
        free(J->scratch);
        free(J);
        return 0;
    }
#endif
    c->jit = J;
    tab_clear(J);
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
    smap_release(&J->sh);
    smap_release(&J->em);
    code_free(J->mem, ARENA_SIZE);
    free(J->scratch);
    free(J);
    c->jit = NULL;
}

void b32_jit_sync(b32_cpu *c)
{
    if (c->jit && (c->jit_x87_live || c->jit_mx_live)) ((void (*)(b32_cpu *))c->jit->sync_c)(c);
    c->jit_nx = 0;
}

void b32_jit_unpark(b32_cpu *c)
{
    if (c->jit && c->jit_x87_live == 2) ((void (*)(b32_cpu *))c->jit->sync_c)(c);
}

void b32_jit_flush(b32_cpu *c)
{
    if (!c->jit) return;
    c->jit->used = c->jit->base_used;
    c->jit->ntrap = 0;
    smap_clear(&c->jit->sh);
    smap_clear(&c->jit->em);
    tab_clear(c->jit);
}

const b32_insn *b32_jit_run(b32_cpu *c, b32_block *b)
{
    struct b32_jit *J = c->jit;
    enter_fn f = (enter_fn)(uintptr_t)J->enter;
    const b32_insn *r;
    if (b->eip != c->sentinel) tab_put(J, b->eip, b->jit);
    r = f(c, b->jit);
    if (c->jit_sh_site) shadow_request(c);
    if (c->jit_em_want) {
        /* a jump found no eip map for the page of its target */
        c->jit_em_want = 0;
        if (!smap_commit(&J->em, c->jit_em_eip >> 9, J->emap_miss)) {
            /* no memory for it: translate again, without the map */
            J->emap = NULL;
            c->flush_req = 1;
        }
    }
    return r;
}

#endif /* B32_HOST_JIT */
