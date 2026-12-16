/*
 * bridge32 internal definitions shared by the memory, decoder and CPU code.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_INTERNAL_H
#define B32_INTERNAL_H

/* x86-64 hosts run guest SSE arithmetic on their own SSE unit */
#if defined(__x86_64__) || defined(_M_X64)
#  define B32_HOST_SSE 1
#else
#  define B32_HOST_SSE 0
#endif
/* ... and their x87 arithmetic on the host's x87: inline assembly with GCC
 * and Clang, src/cpu/x87_msvc.asm with MSVC (which has none for x64) */
#if defined(__x86_64__) && (defined(__GNUC__) || defined(__clang__))
#  define B32_HOST_X87 1
#  define B32_HOST_X87_ASM 0
#elif defined(_M_X64) && defined(_MSC_VER)
#  define B32_HOST_X87 1
#  define B32_HOST_X87_ASM 1
#else
#  define B32_HOST_X87 0
#  define B32_HOST_X87_ASM 0
#endif
/* ... and translate guest code to host code (src/cpu/jit.c) */
#if (defined(__x86_64__) || defined(_M_X64)) && !defined(_M_ARM64EC) && \
    (defined(_WIN32) || defined(__linux__) || defined(__APPLE__) || defined(__FreeBSD__))
#  define B32_HOST_JIT 1
#else
#  define B32_HOST_JIT 0
#endif

#include "bridge32/bridge32.h"
#include "cpu/f80.h"

#include <setjmp.h>
#include <stdint.h>
#include <string.h>

#if B32_HOST_X87_ASM
/* x87_msvc.asm. b32_x87_op: *r = *a op *b (op as in ops_fpu.c's arith),
 * *sw = the status word right after the operation. */
unsigned b32_x87_fnstcw(void);
void b32_x87_fldcw(unsigned cw);
unsigned b32_x87_fnstsw(void);
void b32_x87_fnclex(void);
void b32_x87_op(unsigned op, const void *a, const void *b, void *r, uint16_t *sw);
/* b32_x87_trans: one x87 transcendental on the host (op as in ops_fpu.c's
 * host_trans), a = st0 and b = st1 in, results in r0 and r1 */
void b32_x87_trans(unsigned op, const void *a, const void *b, void *r0, void *r1, uint16_t *sw);
#endif

#if defined(_MSC_VER)
#  define B32_INLINE static __forceinline
#  define B32_NORETURN __declspec(noreturn)
#  define B32_LIKELY(x) (x)
#  define B32_UNLIKELY(x) (x)
#else
#  define B32_INLINE static inline __attribute__((always_inline))
#  define B32_NORETURN __attribute__((noreturn))
#  define B32_LIKELY(x) __builtin_expect(!!(x), 1)
#  define B32_UNLIKELY(x) __builtin_expect(!!(x), 0)
#endif

/* ------------------------------------------------------------------------ */
/* Guest memory                                                             */
/* ------------------------------------------------------------------------ */

/* Per-page flag bits. One byte per 4 KiB guest page. */
enum {
    B32_PF_R      = 1,   /* guest may read                                   */
    B32_PF_W      = 2,   /* guest may write                                  */
    B32_PF_X      = 4,   /* guest may execute                                */
    B32_PF_MAPPED = 8,   /* committed on the host                            */
    B32_PF_CODE   = 16   /* translated code was built from this page         */
};

#define B32_NUM_PAGES (1u << 20)
/* Bytes reserved past 4 GiB, so an access that starts just below 4 GiB and
 * runs over the end stays inside the reservation. Never committed. */
#define B32_GUARD_SIZE (0x10010000u)
/* The guest view (below) also has this much reserved and inaccessible
 * right below guest address 0. With the guard above 4 GiB, translated code
 * can address guest memory as view + register + a constant under 32 KiB
 * either way, and bt with a register bit offset (which reaches 256 MiB
 * either way) can run as it is: a sum that leaves the 4 GiB faults, and
 * the slow path does the access with the wrap-around it should have. */
#define B32_GLOW_SIZE  (0x10010000u)

struct b32_mem {
    uint8_t  *base;       /* host address of guest address 0                */
    uint8_t  *pflags;     /* B32_NUM_PAGES entries                          */
    uint32_t  code_gen;   /* bumped whenever translated code may be stale   */
    size_t    host_page;  /* host commit granularity                        */
    /* The guest view: the same memory mapped again, with host protection
     * that follows the guest's (mem.c), or NULL. For translated code only. */
    uint8_t  *gbase;
    void     *hmap;       /* Windows: the section both views map            */
    int       fd;         /* Linux: the memory object both views map        */
};

/* Called when a write hits a page with translated code on it. */
void b32_mem_code_written(b32_mem *mem, uint32_t page);
/* Called when a block is decoded from a page: writes to it must be seen. */
void b32_mem_code_built(b32_mem *mem, uint32_t page);

B32_INLINE uint8_t *b32_host(const b32_mem *m, uint32_t a) { return m->base + a; }

/* ------------------------------------------------------------------------ */
/* CPU                                                                      */
/* ------------------------------------------------------------------------ */

/* Lazy flag state. cc_op names the last flag-setting operation; the status
 * flags are recomputed from cc_res/cc_a/cc_b on demand. CC_EAGER means the
 * status bits in eflags are current. The low two bits are the size:
 * 0 = 8-bit, 1 = 16-bit, 2 = 32-bit. */
enum {
    B32_CC_EAGER = 0,
    B32_CC_ADD   = 1 << 2,
    B32_CC_ADC   = 2 << 2,
    B32_CC_SUB   = 3 << 2,
    B32_CC_SBB   = 4 << 2,
    B32_CC_LOGIC = 5 << 2,
    B32_CC_INC   = 6 << 2,
    B32_CC_DEC   = 7 << 2,
    /* The JIT's spill of the host's flags: cc_res bit 0 is OF, bits 8..15
     * are what lahf gave (SF ZF - AF - PF - CF) */
    B32_CC_LAHF  = 8 << 2
};

#define B32_NOREG 8   /* index of the always-zero pseudo register */

typedef struct b32_insn b32_insn;
typedef struct b32_block b32_block;
typedef void (*b32_handler)(b32_cpu *cpu, const b32_insn *in);

/* One decoded instruction. The decoder fills this in once; the handler runs
 * it each time, and the JIT (jit.c) translates from the same records. */
struct b32_insn {
    b32_handler fn;
    uint32_t addr;     /* guest eip of the instruction                        */
    uint32_t disp;     /* memory operand displacement                         */
    uint32_t imm;      /* first immediate (or branch target for jumps/calls)  */
    uint32_t imm2;     /* second immediate (enter's nesting level, ...)       */
    uint8_t  len;      /* encoded length in bytes                             */
    uint8_t  op;       /* sub-operation: ALU kind, condition code, ...        */
    uint8_t  osz;      /* operand size in bytes: 1, 2 or 4                    */
    uint8_t  mem;      /* 1 when the r/m operand is memory                    */
    uint8_t  reg;      /* modrm.reg, or the register encoded in the opcode    */
    uint8_t  rm;       /* modrm.rm register when mem == 0                     */
    uint8_t  base;     /* base register, or B32_NOREG                         */
    uint8_t  index;    /* index register, or B32_NOREG                        */
    uint8_t  scale;    /* index shift, 0..3                                   */
    uint8_t  seg;      /* segment for the memory operand (B32_DS by default)  */
    uint8_t  rep;      /* 0, 1 = F3 (rep/repe), 2 = F2 (repne)                */
    uint8_t  asz16;    /* 16-bit addressing (0x67 prefix)                     */
    uint8_t  opcode;   /* primary opcode byte (after 0F if two-byte)          */
    uint8_t  two_byte; /* 1 for 0F xx opcodes                                 */
};

/* A decoded block (cpu.c). The JIT keeps its host code in `jit`. */
struct b32_block {
    uint32_t   eip;
    uint32_t   end;          /* address just past the last instruction      */
    b32_block *hnext;        /* hash chain                                  */
    b32_block *succ[2];      /* cached successors                           */
    uint32_t   succ_eip[2];
    uint32_t   n;            /* records, including a trailing goto          */
    uint32_t   real;         /* guest instructions (n without the goto)     */
    void      *jit;          /* host code, or NULL                          */
    uint32_t   jit_tried;    /* translation was attempted                   */
    b32_insn   insn[1];      /* n entries                                   */
};

struct b32_cpu {
    uint32_t r[9];        /* eax ecx edx ebx esp ebp esi edi, then a zero    */
    uint32_t eip;
    uint32_t eflags;      /* non-status bits always; status bits if EAGER    */
    uint32_t cc_op;
    uint32_t cc_res, cc_a, cc_b;
    uint32_t cc_cf;       /* carry in (ADC/SBB) or preserved CF (INC/DEC)    */
    uint32_t seg_base[6];
    uint16_t seg_sel[6];

    b32_mem *mem;
    uint8_t *mbase;       /* mem->base, cached                               */
    uint8_t *pflags;      /* mem->pflags, cached                             */

    const b32_insn *cur;  /* instruction being executed, for fault eip       */
    const b32_insn *cur_first; /* first record of cur's block not yet counted
                                  as retired, for the count after a fault  */
    jmp_buf *jb;          /* where faults unwind to                          */
    b32_exit_info exit;   /* filled in by whatever ends the run              */
    volatile int stop_req;
    uint32_t sentinel;
    uint32_t code_gen;    /* mem->code_gen as of the last cache check         */
    uint32_t cpuid_features;  /* CPUID.1:EDX reported to the guest           */

    struct b32_cache *cache;
    b32_cpu_stats stats;

    /* JIT (jit.c). Translated code runs until stats.instructions reaches
     * jit_limit; anything that needs the run loop's attention (a stop, a
     * write to translated code) sets it to 0. */
    uint64_t jit_limit;
    uint64_t jit_base;        /* the count when host code was entered     */
    uint8_t *jit_mbase;       /* guest memory as host code reaches it     */
    struct b32_jit *jit;      /* NULL when the JIT is off                 */
    uint32_t jit_host_mx;     /* the host's MXCSR while the guest's is loaded */
    uint32_t jit_mx_tmp;
    uint8_t jit_mx_live;      /* host code runs with the guest's MXCSR and
                               * xmm registers on the host                */
    uint8_t jit_host_xmm[32]; /* the host's xmm6 and xmm7 meanwhile (Windows) */
    uint8_t jit_x87_live;     /* ... and the guest's x87 state, from:     */
                              /* (2: during a host function that returns a
                               * float; see call_fn_fp in jit.c)          */
    uint64_t jit_args[33];    /* a direct call's arguments (call_fn_dir)  */
    uint64_t jit_ret;         /* and its result                           */
    uint8_t jit_fret_set;     /* that function's result waits in:         */
    uint8_t jit_fret[10];     /* as an 80-bit value, for fld              */
    uint8_t jit_x87_img[108]; /* the fnsave/frstor image                  */
    uint16_t jit_host_fcw;    /* the host's x87 control word meanwhile    */
    uint16_t jit_nx_fcw;      /* the x87 control word at call_fn_nx       */
    uint8_t jit_nx;           /* inside a function called by call_fn_nx   */
    uint8_t jit_fdir;         /* inside one called by call_fn_fd          */
    uint8_t jit_off;          /* the user turned the JIT off              */
    /* The x87's last opcode and operand address (fop, fdp) are recorded
     * only while an x87 exception is unmasked, as CPUs since Haswell and
     * Zen record them only for an instruction that faults. The default;
     * with BRIDGE32_X87_POINTERS=exact every x87 instruction records
     * them, as older CPUs do. */
    uint8_t x87_ptr_fault;
    /* The shadow of the guest's jump tables (jit.c): the slot a miss fills,
     * and what a jump that found its slot's page absent asks for. */
    uint64_t jit_sh_slot;
    uint8_t *jit_sh_site;
    uint32_t jit_sh_ea;
    /* The eip map (jit.c): a jump found no map for the page of this eip */
    uint32_t jit_em_eip;
    uint8_t jit_em_want;
    uint8_t flush_req;        /* translated code assumed something that changed */

    /* x87: physical registers; st(i) is st[(top + i) & 7] */
    struct b32_fpu {
        b32_f80  st[8];
        uint16_t cw, sw;     /* sw without the TOP field              */
        uint8_t  top;
        uint8_t  empty;      /* bit per physical register: tag empty  */
        uint16_t fop;        /* last non-control instruction: opcode   */
        uint32_t fip, fdp;   /* its eip and memory operand address     */
    } fpu;
    /* SSE */
    uint32_t mxcsr;
    uint8_t  fp_model;    /* b32_fp_model: whose rcpps/rsqrtps results    */
    uint8_t  soft_fp;     /* 1: never use the host's floating-point unit  */
    uint8_t  host_cw_saved; /* the host x87 control word was changed ...   */
    uint16_t host_cw;     /* ... from this, put back when a run ends      */
    union { uint8_t b[16]; uint32_t d[4]; uint64_t q[2]; } xmm[8];

    /* leaf: the function never runs guest code and never ends the run, so
     * translated code may call it directly (jit.c); 2 when it also leaves
     * the x87 alone, 3 when all it does with the guest's x87 is return a
     * float through the call bridge (see b32_proc_last_import_leaf) */
    struct b32_hle_entry {
        b32_hle_fn fn; void *user; int leaf;
        /* A call bridge function translated code may call itself, without
         * fn (b32_bridge_direct): its arguments are dn 32-bit values on
         * the stack and its result one more or none. */
        uint8_t dn, dvoid;
        /* park: a call bridge function that is not a leaf, called with the
         * guest's x87 state left where it is (call_fn_fp in jit.c); whatever
         * looks at that state from C calls b32_jit_unpark first */
        uint8_t park;
        void (*dfn)(void *p, void *duser, const void *args, void *ret);
        void *dp, *duser;
    } *hle;
    int hle_count, hle_cap;
    int hle_cur;              /* HLE function running now, or -1          */

    /* The CPUs of one process's threads form a ring and share the HLE
     * table: b32_cpu_add_hle on one updates them all. */
    b32_cpu *sibling;
    /* With B32_STOP_SLICE in stop_req: when stats.instructions reaches
     * slice_end the run loop calls slice_fn, which lets another thread run
     * and sets the next slice_end (loader/thread.c). Otherwise slice_end
     * is the largest count there is: translated code runs up to it. */
    uint64_t slice_end;
    void (*slice_fn)(b32_cpu *c, void *user);
    void *slice_user;
};

/* b32_cpu.stop_req bits */
enum {
    B32_STOP_ONCE  = 1,   /* b32_cpu_stop: the run that sees it ends, and clears it */
    B32_STOP_DEAD  = 2,   /* every run ends at once, from now on (a thread that exits) */
    B32_STOP_SLICE = 4    /* time slices: see slice_end                  */
};

/* A CPU for another thread of the same guest: the same memory, HLE table
 * and settings as `of`, its own registers and translated code. */
b32_cpu *b32_cpu_create_sibling(b32_cpu *of);

/* Exits. These record the reason and unwind to b32_cpu_run. */
B32_NORETURN void b32_raise_page_fault(b32_cpu *c, uint32_t addr, int write, int exec);
B32_NORETURN void b32_raise(b32_cpu *c, b32_exit reason);

/* Sets the exit for an instruction that ends the block normally (int n,
 * hlt, ...). eip is the address to report; the run loop stops after the
 * current block. */
void b32_set_exit(b32_cpu *c, b32_exit reason, uint32_t eip);

/* ------------------------------------------------------------------------ */
/* Guest memory access from instructions                                    */
/* ------------------------------------------------------------------------ */

uint32_t b32_rd_slow(b32_cpu *c, uint32_t a, unsigned size);
void     b32_wr_slow(b32_cpu *c, uint32_t a, uint32_t v, unsigned size);
uint64_t b32_rd64_slow(b32_cpu *c, uint32_t a);
void     b32_wr64_slow(b32_cpu *c, uint32_t a, uint64_t v);

#define B32_FAST_RD(c, a, sz) \
    (((a) & 0xFFFu) <= 0x1000u - (sz) && ((c)->pflags[(a) >> 12] & B32_PF_R))
#define B32_FAST_WR(c, a, sz) \
    (((a) & 0xFFFu) <= 0x1000u - (sz) && \
     ((c)->pflags[(a) >> 12] & (B32_PF_W | B32_PF_CODE)) == B32_PF_W)

B32_INLINE uint32_t b32_rd8(b32_cpu *c, uint32_t a)
{
    if (B32_LIKELY(c->pflags[a >> 12] & B32_PF_R)) return c->mbase[a];
    return b32_rd_slow(c, a, 1);
}
B32_INLINE uint32_t b32_rd16(b32_cpu *c, uint32_t a)
{
    if (B32_LIKELY(B32_FAST_RD(c, a, 2))) { uint16_t v; memcpy(&v, c->mbase + a, 2); return v; }
    return b32_rd_slow(c, a, 2);
}
B32_INLINE uint32_t b32_rd32(b32_cpu *c, uint32_t a)
{
    if (B32_LIKELY(B32_FAST_RD(c, a, 4))) { uint32_t v; memcpy(&v, c->mbase + a, 4); return v; }
    return b32_rd_slow(c, a, 4);
}
B32_INLINE uint64_t b32_rd64(b32_cpu *c, uint32_t a)
{
    if (B32_LIKELY(B32_FAST_RD(c, a, 8))) { uint64_t v; memcpy(&v, c->mbase + a, 8); return v; }
    return b32_rd64_slow(c, a);
}
B32_INLINE void b32_wr8(b32_cpu *c, uint32_t a, uint32_t v)
{
    if (B32_LIKELY((c->pflags[a >> 12] & (B32_PF_W | B32_PF_CODE)) == B32_PF_W)) { c->mbase[a] = (uint8_t)v; return; }
    b32_wr_slow(c, a, v, 1);
}
B32_INLINE void b32_wr16(b32_cpu *c, uint32_t a, uint32_t v)
{
    if (B32_LIKELY(B32_FAST_WR(c, a, 2))) { uint16_t t = (uint16_t)v; memcpy(c->mbase + a, &t, 2); return; }
    b32_wr_slow(c, a, v, 2);
}
B32_INLINE void b32_wr32(b32_cpu *c, uint32_t a, uint32_t v)
{
    if (B32_LIKELY(B32_FAST_WR(c, a, 4))) { memcpy(c->mbase + a, &v, 4); return; }
    b32_wr_slow(c, a, v, 4);
}
B32_INLINE void b32_wr64(b32_cpu *c, uint32_t a, uint64_t v)
{
    if (B32_LIKELY(B32_FAST_WR(c, a, 8))) { memcpy(c->mbase + a, &v, 8); return; }
    b32_wr64_slow(c, a, v);
}

/* Checks that [a, a+size) is writable without writing, so instructions that
 * store several values can fault before changing anything. */
void b32_probe_write(b32_cpu *c, uint32_t a, uint32_t size);
void b32_probe_read(b32_cpu *c, uint32_t a, uint32_t size);

/* ------------------------------------------------------------------------ */
/* Flags                                                                    */
/* ------------------------------------------------------------------------ */

uint32_t b32_flags_status(const b32_cpu *c);   /* the six status flags     */
int      b32_cond(const b32_cpu *c, unsigned cc);
uint32_t b32_get_cf(const b32_cpu *c);

B32_INLINE uint32_t b32_get_eflags_full(const b32_cpu *c)
{
    return (c->eflags & ~(uint32_t)B32_FLAGS_STATUS) | b32_flags_status(c) | 2u;
}
/* Sets the status bits from `st` (other bits untouched) and goes eager. */
B32_INLINE void b32_set_status(b32_cpu *c, uint32_t st)
{
    c->eflags = (c->eflags & ~(uint32_t)B32_FLAGS_STATUS) | (st & B32_FLAGS_STATUS);
    c->cc_op = B32_CC_EAGER;
}
B32_INLINE void b32_set_cc(b32_cpu *c, uint32_t op, uint32_t res, uint32_t a, uint32_t b)
{
    c->cc_op = op; c->cc_res = res; c->cc_a = a; c->cc_b = b;
}
extern const uint8_t b32_parity_table[256];  /* PF bit (0x04) for each byte */

/* ------------------------------------------------------------------------ */
/* Decoder                                                                  */
/* ------------------------------------------------------------------------ */

/* Decodes the instruction at `eip`. Fetch faults unwind like any fault.
 * Returns 1 when the instruction ends a block (any control transfer or exit).
 * Undecodable bytes produce an instruction whose handler raises #UD. */
int b32_decode(b32_cpu *c, uint32_t eip, b32_insn *out);

/* x87 decoding (ops_fpu.c): picks the handler for opcode D8-DF with the
 * ModRM already in `o`; modrm_byte is the raw byte. */
uint32_t b32_approx(int model, int rsqrt, uint32_t x);
int b32_simd_opcode(unsigned op);
int b32_simd_has_imm8(unsigned op);
int b32_simd_select(b32_insn *in, unsigned op, unsigned pfx);
void b32_x87_select(b32_insn *o, unsigned opcode, unsigned modrm_byte);
void b32_fpu_reset(b32_cpu *c);
/* The register stack, for HLE code: push (0 on an unmasked stack overflow),
 * pop (indefinite with a stack fault when empty) and read st(i). */
int     b32_fpu_push80(b32_cpu *c, b32_f80 v);
b32_f80 b32_fpu_pop80(b32_cpu *c);
b32_f80 b32_fpu_st80(const b32_cpu *c, unsigned i);
/* x87 records the JIT may run on the host's x87 (ops_fpu.c) */
enum {
    B32_X87J_OK = 1,      /* runs as is                                  */
    B32_X87J_CTRL = 2,    /* a control instruction: fip/fop/fdp stay     */
    B32_X87J_RD = 4,      /* reads its memory operand                    */
    B32_X87J_WR = 8,      /* writes it                                   */
    B32_X87J_FCMOV = 16,  /* reads the guest's EFLAGS                    */
    B32_X87J_FCOMI = 32,  /* writes them                                 */
    B32_X87J_FLDCW = 64,  /* may unmask an exception                     */
    B32_X87J_SWAX = 128,  /* fnstsw ax                                   */
    B32_X87J_STENV = 1 << 16,   /* fnstenv, 32-bit layout                */
    B32_X87J_LDENV = 1 << 17    /* fldenv, 32-bit layout                 */
};
unsigned b32_x87_jit_class(const b32_insn *in);
int  b32_x87_to_image(b32_cpu *c, uint8_t img[108]);
void b32_x87_from_image(b32_cpu *c, const uint8_t img[108]);
/* 0F AE /0../3: fxsave fxrstor ldmxcsr stmxcsr; 9B: fwait */
extern const b32_handler b32_h_fxsave, b32_h_fxrstor, b32_h_ldmxcsr, b32_h_stmxcsr, b32_h_fwait;

/* Handlers the run loop and decoder share. */
void b32_h_ud(b32_cpu *c, const b32_insn *in);
void b32_h_goto(b32_cpu *c, const b32_insn *in);   /* eip = in->imm      */

/* ------------------------------------------------------------------------ */
/* Register helpers                                                         */
/* ------------------------------------------------------------------------ */

B32_INLINE uint32_t b32_greg8(const b32_cpu *c, unsigned i)
{
    return (c->r[i & 3] >> ((i & 4) << 1)) & 0xFFu;
}
B32_INLINE void b32_sreg8(b32_cpu *c, unsigned i, uint32_t v)
{
    unsigned sh = (i & 4) << 1;
    c->r[i & 3] = (c->r[i & 3] & ~(0xFFu << sh)) | ((v & 0xFFu) << sh);
}
B32_INLINE void b32_sreg16(b32_cpu *c, unsigned i, uint32_t v)
{
    c->r[i] = (c->r[i] & 0xFFFF0000u) | (v & 0xFFFFu);
}

B32_INLINE uint32_t b32_ea(const b32_cpu *c, const b32_insn *in)
{
    uint32_t a = in->disp + c->r[in->base] + (c->r[in->index] << in->scale);
    if (B32_UNLIKELY(in->asz16)) a &= 0xFFFFu;
    return a + c->seg_base[in->seg];
}

#endif /* B32_INTERNAL_H */
