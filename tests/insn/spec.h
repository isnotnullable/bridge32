/*
 * Single-instruction test cases: shared layout and the case generator.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * A case is one instruction plus a full input state. b32_refgen (a 32-bit
 * program) runs each case on the real CPU and writes the input and the
 * observed output to a vector file; b32_insntest (64-bit) replays the file
 * through the emulator and compares. Both sides map the same guest
 * addresses, so pushed return addresses and pointers match exactly.
 */
#ifndef B32_SPEC_H
#define B32_SPEC_H

#include <stdint.h>

/* Scratch data and stack live in one region; the code page is separate. */
#define SPEC_REGION      0x30000000u
#define SPEC_REGION_SIZE 0x00020000u
#define SPEC_STACK_LO    (SPEC_REGION + 0x10000u)
#define SPEC_STACK_WIN   128u
#define SPEC_ESP0        (SPEC_STACK_LO + 64u)
#define SPEC_DATA_LO     (SPEC_REGION + 0x18000u)
#define SPEC_DATA_WIN    64u
#define SPEC_CODE        0x31000000u
#define SPEC_CODE_SIZE   0x00001000u
#define SPEC_INSN_ADDR   (SPEC_CODE + 0x100u)

#define SPEC_FLAGS_ALL   0x8D5u   /* CF PF AF ZF SF OF */

/* Special handling refgen applies to the observed output. */
enum { SPEC_FIX_NONE = 0, SPEC_FIX_PUSHF = 1, SPEC_FIX_REP = 2 };

/* x87/SSE state: the first 288 bytes of an FXSAVE image (control and
 * status words, abridged tags, MXCSR, ST0-ST7, XMM0-XMM7). */
#define SPEC_FX_SIZE 288

/* How x87/SSE results are compared (spec_case.fpcmp). */
enum {
    SPEC_FP_TOL = 1,     /* ST0 and ST1 within a relative 2^-50 (transcendentals) */
    SPEC_FP_TOL_PS = 2   /* XMM single lanes within a relative 2^-11 (rcp, rsqrt) */
};

typedef struct spec_case {
    char     name[40];
    uint8_t  insn[16];
    int      len;
    uint32_t regs[8];            /* eax ecx edx ebx esp ebp esi edi */
    uint32_t eflags;             /* input eflags (without TF)       */
    uint8_t  data[SPEC_DATA_WIN];
    uint8_t  stack[SPEC_STACK_WIN];
    uint32_t flagmask;           /* status flags to compare          */
    uint32_t regmask;            /* registers to compare (bit per reg) */
    int      fix;
    int      fp;                 /* 1: fx holds the x87/SSE input state */
    uint8_t  fx[SPEC_FX_SIZE];
    uint16_t fswmask;            /* x87 status word bits to compare  */
    int      fpcmp;              /* SPEC_FP_* */
} spec_case;

/* The x87/SSE state every case starts from unless it sets its own: what
 * FNINIT and a default MXCSR leave. */
void spec_fx_default(uint8_t fx[SPEC_FX_SIZE]);

int         spec_template_count(void);
const char *spec_template_name(int t);

/* Fills `out` with a random case for template t. rng is the generator state
 * (any nonzero seed); the same seed gives the same cases everywhere. */
void spec_make(int t, uint64_t *rng, spec_case *out);

#endif
