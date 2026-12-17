/*
 * Record layout of the SSE/MMX handlers (ops_simd.c), shared with the JIT.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_SIMD_H
#define B32_SIMD_H

#include "../b32_internal.h"

/* in->imm2 bits */
enum {
    V_X = 0x01,      /* xmm operands (else mm)                      */
    V_AL = 0x02,     /* a 16-byte memory operand must be aligned     */
    V_DBL = 0x04,    /* double precision lanes                       */
    V_SCAL = 0x08,   /* scalar: only the low lane                    */
    V_SRCMM = 0x10,  /* the source is an mm register (mixed forms)   */
    V_DSTMM = 0x20   /* the destination is an mm register            */
};

/* in->op of b32_h_pint */
enum {
    P_ADDB, P_ADDW, P_ADDD, P_ADDQ, P_SUBB, P_SUBW, P_SUBD, P_SUBQ,
    P_ADDSB, P_ADDSW, P_ADDUSB, P_ADDUSW, P_SUBSB, P_SUBSW, P_SUBUSB, P_SUBUSW,
    P_MULLW, P_MULHW, P_MULHUW, P_MULUDQ, P_MADDWD, P_SADBW, P_AVGB, P_AVGW,
    P_MINUB, P_MAXUB, P_MINSW, P_MAXSW,
    P_CMPEQB, P_CMPEQW, P_CMPEQD, P_CMPGTB, P_CMPGTW, P_CMPGTD,
    P_AND, P_ANDN, P_OR, P_XOR,
    P_PACKSSWB, P_PACKSSDW, P_PACKUSWB,
    P_UNPLBW, P_UNPLWD, P_UNPLDQ, P_UNPLQDQ, P_UNPHBW, P_UNPHWD, P_UNPHDQ, P_UNPHQDQ,
    P_SRLW, P_SRLD, P_SRLQ, P_SRAW, P_SRAD, P_SLLW, P_SLLD, P_SLLQ, P_SRLDQ, P_SLLDQ
};

/* in->op of b32_h_smov */
enum {
    M_LOAD16,      /* movups movaps movdqu movdqa movupd movapd: xmm <- xmm/m128 */
    M_STORE16,     /* the same, xmm/m128 <- xmm (movnt* too)                    */
    M_MOVSS, M_MOVSD,             /* load: zero the rest; reg: merge the low lane */
    M_MOVSS_ST, M_MOVSD_ST,
    M_MOVLP, M_MOVHP, M_MOVLP_ST, M_MOVHP_ST,   /* movlps/movlpd/movhlps, movhps/movhpd/movlhps */
    M_MOVQ_X,      /* F3 0F 7E: xmm <- xmm/m64, upper cleared                  */
    M_MOVQ_X_ST,   /* 66 0F D6: xmm/m64 <- xmm (reg form clears the upper)     */
    M_MOVD_LOAD,   /* 0F 6E / 66 0F 6E: mm/xmm <- r/m32                         */
    M_MOVD_STORE,  /* 0F 7E / 66 0F 7E: r/m32 <- mm/xmm                         */
    M_MOVQ_MM,     /* 0F 6F: mm <- mm/m64                                       */
    M_MOVQ_MM_ST,  /* 0F 7F / 0F E7: mm/m64 <- mm                               */
    M_MOVQ2DQ, M_MOVDQ2Q,
    M_MOVNTI
};

/* in->op of b32_h_farith */
enum { F_ADD, F_SUB, F_MUL, F_DIV, F_MIN, F_MAX, F_SQRT, F_RCP, F_RSQRT };

/* in->op of b32_h_cvt */
enum {
    C_SI2SS, C_SI2SD,          /* r/m32 -> low lane                                */
    C_SS2SI, C_SD2SI,          /* low lane -> r32 (in->imm 1: truncate)            */
    C_PI2PS, C_PI2PD,          /* mm/m64 -> 2 lanes                                */
    C_PS2PI, C_PD2PI,          /* -> mm (in->imm 1: truncate)                      */
    C_SS2SD, C_SD2SS, C_PS2PD, C_PD2PS,
    C_DQ2PS, C_PS2DQ, C_DQ2PD, C_PD2DQ   /* in->imm 1: truncate                    */
};

/* b32_simd_jit_class: an MMX, SSE or SSE2 instruction the host can run as
 * it is, with the same prefix, opcode and immediate, once its operands are
 * the host's: the same xmm registers (B32_SIMDJ_X: the host's xmm0..7 and
 * MXCSR must hold the guest's), the same mm registers (B32_SIMDJ_MM: the
 * host's x87 must hold the guest's, whose registers the mm registers are),
 * guest general registers in their host registers and the memory operand
 * at its host address. Bits 8..15: the size of the memory operand in
 * bytes. */
enum {
    B32_SIMDJ_OK = 1,
    B32_SIMDJ_WR = 2,      /* writes its memory operand (else reads it)      */
    B32_SIMDJ_FP = 4,      /* floating point: the handler's under soft_fp    */
    B32_SIMDJ_GREG = 8,    /* ModRM.reg is a general register                */
    B32_SIMDJ_GRM = 16,    /* ModRM.rm, when a register, is a general one    */
    B32_SIMDJ_FLAGS = 32,  /* sets the status flags                          */
    B32_SIMDJ_AL = 64,     /* a 16-byte memory operand must be aligned       */
    B32_SIMDJ_MM = 128,    /* mm registers, or the switch to MMX (emms too)  */
    B32_SIMDJ_X = 0x10000  /* xmm registers or MXCSR                         */
};
unsigned b32_simd_jit_class(const b32_insn *in);

/* the mov handler, for the JIT to recognise movnti */
extern const b32_handler b32_h_smov;

#endif /* B32_SIMD_H */
