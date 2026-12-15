/*
 * Instruction test case generator.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Templates describe an encoding in a tiny text form:
 *   XX        a literal byte (hex)
 *   +r        add a register number to the previous byte
 *   /r /0../7 a ModRM byte (reg field random or fixed); suffix M or R
 *             forces a memory or register operand
 *   ib iw id  immediates; iz is iw or id by operand size
 *   ic        a shift count immediate (0..40)
 *   rel8 rel32  branch displacements
 *   moffs     a 32-bit absolute address inside the data window
 *   rimm      ret's 16-bit pop count (small)
 *   eimm      enter's size (iw) and nesting level (ib)
 * Memory operands always resolve into the data window; the generator picks
 * the addressing form and sets the base and index registers to match.
 */
#include "spec.h"

#include <stdio.h>
#include <string.h>

enum {
    K_PLAIN, K_SHIFT, K_SHIFT_CL, K_SHLD, K_SHLD_CL, K_BTR, K_BSF, K_DIV,
    K_STR, K_PUSHF, K_POPF, K_ENTER, K_LEAVE, K_CMPX, K_CMPX8B, K_XLAT,
    K_LOOP, K_AAM, K_FPU, K_SIMD
};

/* K_FPU details in tmpl.sub: the memory operand type (low 4 bits), the
 * operand domain (bits 4-7) and comparison options (bits 8 up). */
enum { FM_NONE, FM_F32, FM_F64, FM_F80, FM_I16, FM_I32, FM_I64, FM_BCD };
enum { FD_ANY = 0x00, FD_TRIG = 0x10, FD_POS = 0x20, FD_UNIT = 0x30, FD_SMALL = 0x40, FD_PREM = 0x50, FD_FULL = 0x60 };
enum { FO_CC = 0x100, FO_NOC1 = 0x200, FO_TOL = 0x400 };

/* K_SIMD details in tmpl.sub: the value domain of the registers and the
 * memory operand, and options. */
enum { SD_INT = 0, SD_PS = 1, SD_PD = 2 };
enum { SO_ALIGN = 0x10,   /* a 16-byte memory operand must be aligned (sometimes isn't: #GP) */
       SO_MMX = 0x20,     /* uses mm registers: random x87 state             */
       SO_TOL = 0x40,     /* rcp / rsqrt: compare single lanes within 2^-11 */
       SO_EDI = 0x80 };   /* maskmov: edi points into the data window       */

typedef struct {
    char name[40];
    char enc[48];
    int osz;          /* operand size in bytes */
    int kind;
    int sub;          /* shift kind, shld/shrd, ... */
    uint32_t flags;   /* defined status flags (for K_PLAIN-like kinds) */
} tmpl;

#define MAX_T 2000
static tmpl T[MAX_T];
static int nT = -1;

#define F_ALL SPEC_FLAGS_ALL
#define F_CF 0x001u
#define F_PF 0x004u
#define F_AF 0x010u
#define F_ZF 0x040u
#define F_SF 0x080u
#define F_OF 0x800u
#define F_LOGIC (F_ALL & ~F_AF)
#define F_SZP (F_SF | F_ZF | F_PF)

static void add(const char *name, const char *enc, int osz, int kind, int sub, uint32_t flags)
{
    tmpl *t;
    if (nT >= MAX_T) return;
    t = &T[nT++];
    /* the precision says the cut is meant (GCC 16 warns about "%s" here) */
    snprintf(t->name, sizeof t->name, "%.*s", (int)sizeof t->name - 1, name);
    snprintf(t->enc, sizeof t->enc, "%.*s", (int)sizeof t->enc - 1, enc);
    t->osz = osz; t->kind = kind; t->sub = sub; t->flags = flags;
}

/* Adds 16- and 32-bit variants of an encoding: "%s" in enc is replaced by
 * "66 " for the 16-bit one and "" for the 32-bit one. */
static void add_wd(const char *name, const char *enc, int kind, int sub, uint32_t flags)
{
    char n[64], e[64];
    snprintf(n, sizeof n, "%s.w", name); snprintf(e, sizeof e, enc, "66 ");
    add(n, e, 2, kind, sub, flags);
    snprintf(n, sizeof n, "%s.d", name); snprintf(e, sizeof e, enc, "");
    add(n, e, 4, kind, sub, flags);
}

static void build_x87(void);
static void build_simd(void);

static void build(void)
{
    static const char *alu[8] = { "add", "or", "adc", "sbb", "and", "sub", "xor", "cmp" };
    static const char *sh[8] = { "rol", "ror", "rcl", "rcr", "shl", "shr", "sal", "sar" };
    static const char *cc[16] = { "o", "no", "b", "ae", "e", "ne", "be", "a",
                                  "s", "ns", "p", "np", "l", "ge", "le", "g" };
    char n[64], e[64];
    int i;
    nT = 0;

    for (i = 0; i < 8; i++) {
        uint32_t fl = (i == 1 || i == 4 || i == 6) ? F_LOGIC : F_ALL;
        int b = i * 8;
        snprintf(n, sizeof n, "%s Eb,Gb", alu[i]); snprintf(e, sizeof e, "%02X /r", b);       add(n, e, 1, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Ev,Gv", alu[i]); snprintf(e, sizeof e, "%%s%02X /r", b + 1); add_wd(n, e, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Gb,Eb", alu[i]); snprintf(e, sizeof e, "%02X /r", b + 2);   add(n, e, 1, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Gv,Ev", alu[i]); snprintf(e, sizeof e, "%%s%02X /r", b + 3); add_wd(n, e, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s AL,ib", alu[i]); snprintf(e, sizeof e, "%02X ib", b + 4);   add(n, e, 1, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s eAX,iz", alu[i]); snprintf(e, sizeof e, "%%s%02X iz", b + 5); add_wd(n, e, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Eb,ib", alu[i]); snprintf(e, sizeof e, "80 /%d ib", i);     add(n, e, 1, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Ev,iz", alu[i]); snprintf(e, sizeof e, "%%s81 /%d iz", i);   add_wd(n, e, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "%s Ev,ib", alu[i]); snprintf(e, sizeof e, "%%s83 /%d ib", i);   add_wd(n, e, K_PLAIN, 0, fl);
        snprintf(n, sizeof n, "lock %s Ev,Gv", alu[i]); snprintf(e, sizeof e, "F0 %%s%02X /rM", b + 1);
        if (i != 7) add_wd(n, e, K_PLAIN, 0, fl);
    }
    add("test Eb,Gb", "84 /r", 1, K_PLAIN, 0, F_LOGIC);
    add_wd("test Ev,Gv", "%s85 /r", K_PLAIN, 0, F_LOGIC);
    add("test AL,ib", "A8 ib", 1, K_PLAIN, 0, F_LOGIC);
    add_wd("test eAX,iz", "%sA9 iz", K_PLAIN, 0, F_LOGIC);
    add("test Eb,ib", "F6 /0 ib", 1, K_PLAIN, 0, F_LOGIC);
    add_wd("test Ev,iz", "%sF7 /0 iz", K_PLAIN, 0, F_LOGIC);

    add_wd("inc r", "%s40 +r", K_PLAIN, 0, F_ALL);
    add_wd("dec r", "%s48 +r", K_PLAIN, 0, F_ALL);
    add("inc Eb", "FE /0", 1, K_PLAIN, 0, F_ALL);
    add("dec Eb", "FE /1", 1, K_PLAIN, 0, F_ALL);
    add_wd("inc Ev", "%sFF /0", K_PLAIN, 0, F_ALL);
    add_wd("dec Ev", "%sFF /1", K_PLAIN, 0, F_ALL);

    add("not Eb", "F6 /2", 1, K_PLAIN, 0, F_ALL);
    add_wd("not Ev", "%sF7 /2", K_PLAIN, 0, F_ALL);
    add("neg Eb", "F6 /3", 1, K_PLAIN, 0, F_ALL);
    add_wd("neg Ev", "%sF7 /3", K_PLAIN, 0, F_ALL);
    add("mul Eb", "F6 /4", 1, K_PLAIN, 0, F_CF | F_OF);
    add_wd("mul Ev", "%sF7 /4", K_PLAIN, 0, F_CF | F_OF);
    add("imul Eb", "F6 /5", 1, K_PLAIN, 0, F_CF | F_OF);
    add_wd("imul Ev", "%sF7 /5", K_PLAIN, 0, F_CF | F_OF);
    add("div Eb", "F6 /6", 1, K_DIV, 0, 0);
    add_wd("div Ev", "%sF7 /6", K_DIV, 0, 0);
    add("idiv Eb", "F6 /7", 1, K_DIV, 0, 0);
    add_wd("idiv Ev", "%sF7 /7", K_DIV, 0, 0);
    add_wd("imul Gv,Ev", "%s0F AF /r", K_PLAIN, 0, F_CF | F_OF);
    add_wd("imul Gv,Ev,iz", "%s69 /r iz", K_PLAIN, 0, F_CF | F_OF);
    add_wd("imul Gv,Ev,ib", "%s6B /r ib", K_PLAIN, 0, F_CF | F_OF);

    for (i = 0; i < 8; i++) {
        snprintf(n, sizeof n, "%s Eb,ib", sh[i]); snprintf(e, sizeof e, "C0 /%d ic", i);   add(n, e, 1, K_SHIFT, i, 0);
        snprintf(n, sizeof n, "%s Ev,ib", sh[i]); snprintf(e, sizeof e, "%%sC1 /%d ic", i); add_wd(n, e, K_SHIFT, i, 0);
        snprintf(n, sizeof n, "%s Eb,1", sh[i]);  snprintf(e, sizeof e, "D0 /%d", i);      add(n, e, 1, K_SHIFT, i, 0);
        snprintf(n, sizeof n, "%s Ev,1", sh[i]);  snprintf(e, sizeof e, "%%sD1 /%d", i);    add_wd(n, e, K_SHIFT, i, 0);
        snprintf(n, sizeof n, "%s Eb,CL", sh[i]); snprintf(e, sizeof e, "D2 /%d", i);      add(n, e, 1, K_SHIFT_CL, i, 0);
        snprintf(n, sizeof n, "%s Ev,CL", sh[i]); snprintf(e, sizeof e, "%%sD3 /%d", i);    add_wd(n, e, K_SHIFT_CL, i, 0);
    }
    add_wd("shld Ev,Gv,ib", "%s0F A4 /r ic", K_SHLD, 0, 0);
    add_wd("shld Ev,Gv,CL", "%s0F A5 /r", K_SHLD_CL, 0, 0);
    add_wd("shrd Ev,Gv,ib", "%s0F AC /r ic", K_SHLD, 1, 0);
    add_wd("shrd Ev,Gv,CL", "%s0F AD /r", K_SHLD_CL, 1, 0);

    add_wd("bt Ev,Gv", "%s0F A3 /r", K_BTR, 0, F_CF | F_ZF);
    add_wd("bts Ev,Gv", "%s0F AB /r", K_BTR, 0, F_CF | F_ZF);
    add_wd("btr Ev,Gv", "%s0F B3 /r", K_BTR, 0, F_CF | F_ZF);
    add_wd("btc Ev,Gv", "%s0F BB /r", K_BTR, 0, F_CF | F_ZF);
    for (i = 4; i < 8; i++) {
        static const char *bn[4] = { "bt", "bts", "btr", "btc" };
        snprintf(n, sizeof n, "%s Ev,ib", bn[i - 4]); snprintf(e, sizeof e, "%%s0F BA /%d ib", i);
        add_wd(n, e, K_PLAIN, 0, F_CF | F_ZF);
    }
    add_wd("bsf Gv,Ev", "%s0F BC /r", K_BSF, 0, F_ZF);
    add_wd("bsr Gv,Ev", "%s0F BD /r", K_BSF, 0, F_ZF);

    for (i = 0; i < 16; i++) {
        snprintf(n, sizeof n, "set%s Eb", cc[i]); snprintf(e, sizeof e, "0F %02X /0", 0x90 + i); add(n, e, 1, K_PLAIN, 0, F_ALL);
        snprintf(n, sizeof n, "cmov%s Gv,Ev", cc[i]); snprintf(e, sizeof e, "%%s0F %02X /r", 0x40 + i); add_wd(n, e, K_PLAIN, 0, F_ALL);
        snprintf(n, sizeof n, "j%s rel8", cc[i]); snprintf(e, sizeof e, "%02X rel8", 0x70 + i); add(n, e, 4, K_PLAIN, 0, F_ALL);
        snprintf(n, sizeof n, "j%s rel32", cc[i]); snprintf(e, sizeof e, "0F %02X rel32", 0x80 + i); add(n, e, 4, K_PLAIN, 0, F_ALL);
    }

    add("mov Eb,Gb", "88 /r", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov Ev,Gv", "%s89 /r", K_PLAIN, 0, F_ALL);
    add("mov Gb,Eb", "8A /r", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov Gv,Ev", "%s8B /r", K_PLAIN, 0, F_ALL);
    add("mov Eb,ib", "C6 /0 ib", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov Ev,iz", "%sC7 /0 iz", K_PLAIN, 0, F_ALL);
    add("mov r8,ib", "B0 +r ib", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov r,iz", "%sB8 +r iz", K_PLAIN, 0, F_ALL);
    add("mov AL,moffs", "A0 moffs", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov eAX,moffs", "%sA1 moffs", K_PLAIN, 0, F_ALL);
    add("mov moffs,AL", "A2 moffs", 1, K_PLAIN, 0, F_ALL);
    add_wd("mov moffs,eAX", "%sA3 moffs", K_PLAIN, 0, F_ALL);
    add("mov ES:Gv,Ev", "26 8B /rM", 4, K_PLAIN, 0, F_ALL);
    add("mov CS:Gv,Ev", "2E 8B /rM", 4, K_PLAIN, 0, F_ALL);
    add("mov SS:Gv,Ev", "36 8B /rM", 4, K_PLAIN, 0, F_ALL);
    add("mov DS:Gv,Ev", "3E 8B /rM", 4, K_PLAIN, 0, F_ALL);
    add_wd("movzx Gv,Eb", "%s0F B6 /r", K_PLAIN, 0, F_ALL);
    add("movzx Gd,Ew", "0F B7 /r", 4, K_PLAIN, 0, F_ALL);
    add_wd("movsx Gv,Eb", "%s0F BE /r", K_PLAIN, 0, F_ALL);
    add("movsx Gd,Ew", "0F BF /r", 4, K_PLAIN, 0, F_ALL);
    add_wd("lea Gv,M", "%s8D /rM", K_PLAIN, 0, F_ALL);
    add("xchg Eb,Gb", "86 /r", 1, K_PLAIN, 0, F_ALL);
    add_wd("xchg Ev,Gv", "%s87 /r", K_PLAIN, 0, F_ALL);
    add_wd("xchg eAX,r", "%s90 +r", K_PLAIN, 0, F_ALL);
    add("xadd Eb,Gb", "0F C0 /r", 1, K_PLAIN, 0, F_ALL);
    add_wd("xadd Ev,Gv", "%s0F C1 /r", K_PLAIN, 0, F_ALL);
    add("cmpxchg Eb,Gb", "0F B0 /r", 1, K_CMPX, 0, F_ALL);
    add_wd("cmpxchg Ev,Gv", "%s0F B1 /r", K_CMPX, 0, F_ALL);
    add("cmpxchg8b Mq", "0F C7 /1M", 8, K_CMPX8B, 0, F_ALL);
    add("bswap r32", "0F C8 +r", 4, K_PLAIN, 0, F_ALL);
    add("cbw", "66 98", 2, K_PLAIN, 0, F_ALL);
    add("cwde", "98", 4, K_PLAIN, 0, F_ALL);
    add("cwd", "66 99", 2, K_PLAIN, 0, F_ALL);
    add("cdq", "99", 4, K_PLAIN, 0, F_ALL);
    add("lahf", "9F", 1, K_PLAIN, 0, F_ALL);
    add("sahf", "9E", 1, K_PLAIN, 0, F_ALL);
    add("cmc", "F5", 1, K_PLAIN, 0, F_ALL);
    add("clc", "F8", 1, K_PLAIN, 0, F_ALL);
    add("stc", "F9", 1, K_PLAIN, 0, F_ALL);
    add("cld", "FC", 1, K_PLAIN, 0, F_ALL);
    add("std", "FD", 1, K_PLAIN, 0, F_ALL);
    add("salc", "D6", 1, K_PLAIN, 0, F_ALL);
    add("nop", "90", 1, K_PLAIN, 0, F_ALL);
    add("nop Ev", "0F 1F /0", 4, K_PLAIN, 0, F_ALL);
    add("daa", "27", 1, K_PLAIN, 0, F_ALL & ~F_OF);
    add("das", "2F", 1, K_PLAIN, 0, F_ALL & ~F_OF);
    add("aaa", "37", 1, K_PLAIN, 0, F_AF | F_CF);
    add("aas", "3F", 1, K_PLAIN, 0, F_AF | F_CF);
    add("aam ib", "D4 ib", 1, K_AAM, 0, F_SZP);
    add("aad ib", "D5 ib", 1, K_PLAIN, 0, F_SZP);
    add("xlat", "D7", 1, K_XLAT, 0, F_ALL);

    add_wd("push r", "%s50 +r", K_PLAIN, 0, F_ALL);
    add_wd("pop r", "%s58 +r", K_PLAIN, 0, F_ALL);
    add_wd("push ib", "%s6A ib", K_PLAIN, 0, F_ALL);
    add_wd("push iz", "%s68 iz", K_PLAIN, 0, F_ALL);
    add_wd("push Ev", "%sFF /6", K_PLAIN, 0, F_ALL);
    add_wd("pop Ev", "%s8F /0", K_PLAIN, 0, F_ALL);
    add_wd("pusha", "%s60", K_PLAIN, 0, F_ALL);
    add_wd("popa", "%s61", K_PLAIN, 0, F_ALL);
    add("pushf.d", "9C", 4, K_PUSHF, 0, F_ALL);
    add("pushf.w", "66 9C", 2, K_PUSHF, 0, F_ALL);
    add("popf.d", "9D", 4, K_POPF, 0, F_ALL);
    add("popf.w", "66 9D", 2, K_POPF, 0, F_ALL);
    add_wd("enter", "%sC8 eimm", K_ENTER, 0, F_ALL);
    add_wd("leave", "%sC9", K_LEAVE, 0, F_ALL);

    add("call rel32", "E8 rel32", 4, K_PLAIN, 0, F_ALL);
    add("call Ev", "FF /2", 4, K_PLAIN, 0, F_ALL);
    add("ret", "C3", 4, K_PLAIN, 0, F_ALL);
    add("ret iw", "C2 rimm", 4, K_PLAIN, 0, F_ALL);
    add("rep ret", "F3 C3", 4, K_PLAIN, 0, F_ALL);
    add("jmp rel32", "E9 rel32", 4, K_PLAIN, 0, F_ALL);
    add("jmp rel8", "EB rel8", 4, K_PLAIN, 0, F_ALL);
    add("jmp Ev", "FF /4", 4, K_PLAIN, 0, F_ALL);
    add("loopne", "E0 rel8", 4, K_LOOP, 0, F_ALL);
    add("loope", "E1 rel8", 4, K_LOOP, 0, F_ALL);
    add("loop", "E2 rel8", 4, K_LOOP, 0, F_ALL);
    add("jecxz", "E3 rel8", 4, K_LOOP, 0, F_ALL);
    add("jcxz", "67 E3 rel8", 4, K_LOOP, 0, F_ALL);

    {
        static const struct { const char *n; int op; int sz; } s[] = {
            { "movsb", 0xA4, 1 }, { "movsw", 0xA5, 2 }, { "movsd", 0xA5, 4 },
            { "cmpsb", 0xA6, 1 }, { "cmpsw", 0xA7, 2 }, { "cmpsd", 0xA7, 4 },
            { "stosb", 0xAA, 1 }, { "stosw", 0xAB, 2 }, { "stosd", 0xAB, 4 },
            { "lodsb", 0xAC, 1 }, { "lodsw", 0xAD, 2 }, { "lodsd", 0xAD, 4 },
            { "scasb", 0xAE, 1 }, { "scasw", 0xAF, 2 }, { "scasd", 0xAF, 4 },
        };
        unsigned k;
        for (k = 0; k < sizeof s / sizeof s[0]; k++) {
            const char *p16 = s[k].sz == 2 ? "66 " : "";
            int cmp = s[k].op == 0xA6 || s[k].op == 0xA7 || s[k].op == 0xAE || s[k].op == 0xAF;
            snprintf(n, sizeof n, "%s", s[k].n);      snprintf(e, sizeof e, "%s%02X", p16, s[k].op);    add(n, e, s[k].sz, K_STR, 0, F_ALL);
            snprintf(n, sizeof n, "rep %s", s[k].n);  snprintf(e, sizeof e, "F3 %s%02X", p16, s[k].op); add(n, e, s[k].sz, K_STR, 0, F_ALL);
            if (cmp) {
                snprintf(n, sizeof n, "repne %s", s[k].n); snprintf(e, sizeof e, "F2 %s%02X", p16, s[k].op); add(n, e, s[k].sz, K_STR, 0, F_ALL);
            }
        }
    }
    build_x87();
    build_simd();
}

static void build_x87(void)
{
    static const char *ar[8] = { "fadd", "fmul", "fcom", "fcomp", "fsub", "fsubr", "fdiv", "fdivr" };
    static const char *fi[8] = { "fiadd", "fimul", "ficom", "ficomp", "fisub", "fisubr", "fidiv", "fidivr" };
    char n[64], e[64];
    int i;
    for (i = 0; i < 8; i++) {
        int cmp = i == 2 || i == 3 ? FO_CC : 0;
        snprintf(n, sizeof n, "%s m32", ar[i]); snprintf(e, sizeof e, "D8 /%dM", i); add(n, e, 4, K_FPU, FM_F32 | cmp, F_ALL);
        snprintf(n, sizeof n, "%s m64", ar[i]); snprintf(e, sizeof e, "DC /%dM", i); add(n, e, 4, K_FPU, FM_F64 | cmp, F_ALL);
        snprintf(n, sizeof n, "%s m32int", fi[i]); snprintf(e, sizeof e, "DA /%dM", i); add(n, e, 4, K_FPU, FM_I32 | cmp, F_ALL);
        snprintf(n, sizeof n, "%s m16int", fi[i]); snprintf(e, sizeof e, "DE /%dM", i); add(n, e, 4, K_FPU, FM_I16 | cmp, F_ALL);
        snprintf(n, sizeof n, "%s st,st(i)", ar[i]); snprintf(e, sizeof e, "D8 %02X +f", 0xC0 + 8 * i); add(n, e, 4, K_FPU, cmp, F_ALL);
        snprintf(n, sizeof n, "dc %s st(i)", ar[i]); snprintf(e, sizeof e, "DC %02X +f", 0xC0 + 8 * i); add(n, e, 4, K_FPU, cmp, F_ALL);
        snprintf(n, sizeof n, "de %sp st(i)", ar[i]); snprintf(e, sizeof e, "DE %02X +f", 0xC0 + 8 * i); add(n, e, 4, K_FPU, cmp, F_ALL);
    }
    add("fld m32", "D9 /0M", 4, K_FPU, FM_F32, F_ALL);
    add("fst m32", "D9 /2M", 4, K_FPU, FM_F32, F_ALL);
    add("fstp m32", "D9 /3M", 4, K_FPU, FM_F32, F_ALL);
    add("fld m64", "DD /0M", 4, K_FPU, FM_F64, F_ALL);
    add("fst m64", "DD /2M", 4, K_FPU, FM_F64, F_ALL);
    add("fstp m64", "DD /3M", 4, K_FPU, FM_F64, F_ALL);
    add("fld m80", "DB /5M", 4, K_FPU, FM_F80, F_ALL);
    add("fstp m80", "DB /7M", 4, K_FPU, FM_F80, F_ALL);
    add("fild m16", "DF /0M", 4, K_FPU, FM_I16, F_ALL);
    add("fist m16", "DF /2M", 4, K_FPU, FM_I16 | FD_FULL, F_ALL);
    add("fistp m16", "DF /3M", 4, K_FPU, FM_I16 | FD_FULL, F_ALL);
    add("fisttp m16", "DF /1M", 4, K_FPU, FM_I16 | FD_FULL, F_ALL);
    add("fild m32", "DB /0M", 4, K_FPU, FM_I32, F_ALL);
    add("fist m32", "DB /2M", 4, K_FPU, FM_I32 | FD_FULL, F_ALL);
    add("fistp m32", "DB /3M", 4, K_FPU, FM_I32 | FD_FULL, F_ALL);
    add("fisttp m32", "DB /1M", 4, K_FPU, FM_I32 | FD_FULL, F_ALL);
    add("fild m64", "DF /5M", 4, K_FPU, FM_I64, F_ALL);
    add("fistp m64", "DF /7M", 4, K_FPU, FM_I64 | FD_FULL, F_ALL);
    add("fisttp m64", "DD /1M", 4, K_FPU, FM_I64 | FD_FULL, F_ALL);
    add("fbld", "DF /4M", 4, K_FPU, FM_BCD, F_ALL);
    add("fbstp", "DF /6M", 4, K_FPU, FM_BCD | FD_FULL, F_ALL);
    add("fldcw", "D9 /5M", 4, K_FPU, FM_I16, F_ALL);
    add("fnstcw", "D9 /7M", 4, K_FPU, FM_I16, F_ALL);
    add("fnstsw m16", "DD /7M", 4, K_FPU, FM_I16, F_ALL);
    add("fnstsw ax", "DF E0", 4, K_FPU, FO_CC, F_ALL);

    add("fld st(i)", "D9 C0 +f", 4, K_FPU, 0, F_ALL);
    add("fxch st(i)", "D9 C8 +f", 4, K_FPU, 0, F_ALL);
    add("fst st(i)", "DD D0 +f", 4, K_FPU, 0, F_ALL);
    add("fstp st(i)", "DD D8 +f", 4, K_FPU, 0, F_ALL);
    add("ffree st(i)", "DD C0 +f", 4, K_FPU, 0, F_ALL);
    add("fucom st(i)", "DD E0 +f", 4, K_FPU, FO_CC, F_ALL);
    add("fucomp st(i)", "DD E8 +f", 4, K_FPU, FO_CC, F_ALL);
    add("fcompp", "DE D9", 4, K_FPU, FO_CC, F_ALL);
    add("fucompp", "DA E9", 4, K_FPU, FO_CC, F_ALL);
    add("fcomi st(i)", "DB F0 +f", 4, K_FPU, FO_CC, F_ALL);
    add("fucomi st(i)", "DB E8 +f", 4, K_FPU, FO_CC, F_ALL);
    add("fcomip st(i)", "DF F0 +f", 4, K_FPU, FO_CC, F_ALL);
    add("fucomip st(i)", "DF E8 +f", 4, K_FPU, FO_CC, F_ALL);
    for (i = 0; i < 4; i++) {
        static const char *cn[8] = { "b", "e", "be", "u", "nb", "ne", "nbe", "nu" };
        snprintf(n, sizeof n, "fcmov%s", cn[i]); snprintf(e, sizeof e, "DA %02X +f", 0xC0 + 8 * i); add(n, e, 4, K_FPU, 0, F_ALL);
        snprintf(n, sizeof n, "fcmov%s", cn[i + 4]); snprintf(e, sizeof e, "DB %02X +f", 0xC0 + 8 * i); add(n, e, 4, K_FPU, 0, F_ALL);
    }
    add("fchs", "D9 E0", 4, K_FPU, 0, F_ALL);
    add("fabs", "D9 E1", 4, K_FPU, 0, F_ALL);
    add("ftst", "D9 E4", 4, K_FPU, FO_CC, F_ALL);
    add("fxam", "D9 E5", 4, K_FPU, FO_CC, F_ALL);
    add("fld1", "D9 E8", 4, K_FPU, 0, F_ALL);
    add("fldl2t", "D9 E9", 4, K_FPU, 0, F_ALL);
    add("fldl2e", "D9 EA", 4, K_FPU, 0, F_ALL);
    add("fldpi", "D9 EB", 4, K_FPU, 0, F_ALL);
    add("fldlg2", "D9 EC", 4, K_FPU, 0, F_ALL);
    add("fldln2", "D9 ED", 4, K_FPU, 0, F_ALL);
    add("fldz", "D9 EE", 4, K_FPU, 0, F_ALL);
    add("f2xm1", "D9 F0", 4, K_FPU, FD_UNIT | FO_TOL, F_ALL);
    add("fyl2x", "D9 F1", 4, K_FPU, FD_POS | FO_TOL, F_ALL);
    add("fptan", "D9 F2", 4, K_FPU, FD_TRIG | FO_TOL, F_ALL);
    add("fpatan", "D9 F3", 4, K_FPU, FO_TOL, F_ALL);
    add("fxtract", "D9 F4", 4, K_FPU, 0, F_ALL);
    add("fprem1", "D9 F5", 4, K_FPU, FD_PREM | FO_CC, F_ALL);
    add("fdecstp", "D9 F6", 4, K_FPU, 0, F_ALL);
    add("fincstp", "D9 F7", 4, K_FPU, 0, F_ALL);
    add("fprem", "D9 F8", 4, K_FPU, FD_PREM | FO_CC, F_ALL);
    add("fyl2xp1", "D9 F9", 4, K_FPU, FD_SMALL | FO_TOL, F_ALL);
    add("fsqrt", "D9 FA", 4, K_FPU, 0, F_ALL);
    add("fsincos", "D9 FB", 4, K_FPU, FD_TRIG | FO_TOL, F_ALL);
    add("frndint", "D9 FC", 4, K_FPU, FD_FULL, F_ALL);
    add("fscale", "D9 FD", 4, K_FPU, 0, F_ALL);
    add("fsin", "D9 FE", 4, K_FPU, FD_TRIG | FO_TOL, F_ALL);
    add("fcos", "D9 FF", 4, K_FPU, FD_TRIG | FO_TOL, F_ALL);
    add("fnop", "D9 D0", 4, K_FPU, 0, F_ALL);
    add("fnclex", "DB E2", 4, K_FPU, FO_CC, F_ALL);
    add("fninit", "DB E3", 4, K_FPU, FO_CC, F_ALL);
    add("fwait", "9B", 4, K_FPU, FO_CC, F_ALL);
}

static void build_simd(void)
{
    /* packed integer: 0F xx (MMX) and 66 0F xx (SSE2) */
    static const struct { uint8_t op; const char *n; } pi[] = {
        { 0x60, "punpcklbw" }, { 0x61, "punpcklwd" }, { 0x62, "punpckldq" }, { 0x63, "packsswb" },
        { 0x64, "pcmpgtb" }, { 0x65, "pcmpgtw" }, { 0x66, "pcmpgtd" }, { 0x67, "packuswb" },
        { 0x68, "punpckhbw" }, { 0x69, "punpckhwd" }, { 0x6A, "punpckhdq" }, { 0x6B, "packssdw" },
        { 0x74, "pcmpeqb" }, { 0x75, "pcmpeqw" }, { 0x76, "pcmpeqd" },
        { 0xD1, "psrlw" }, { 0xD2, "psrld" }, { 0xD3, "psrlq" }, { 0xD4, "paddq" }, { 0xD5, "pmullw" },
        { 0xD8, "psubusb" }, { 0xD9, "psubusw" }, { 0xDA, "pminub" }, { 0xDB, "pand" },
        { 0xDC, "paddusb" }, { 0xDD, "paddusw" }, { 0xDE, "pmaxub" }, { 0xDF, "pandn" },
        { 0xE0, "pavgb" }, { 0xE1, "psraw" }, { 0xE2, "psrad" }, { 0xE3, "pavgw" },
        { 0xE4, "pmulhuw" }, { 0xE5, "pmulhw" }, { 0xE8, "psubsb" }, { 0xE9, "psubsw" },
        { 0xEA, "pminsw" }, { 0xEB, "por" }, { 0xEC, "paddsb" }, { 0xED, "paddsw" },
        { 0xEE, "pmaxsw" }, { 0xEF, "pxor" }, { 0xF1, "psllw" }, { 0xF2, "pslld" },
        { 0xF3, "psllq" }, { 0xF4, "pmuludq" }, { 0xF5, "pmaddwd" }, { 0xF6, "psadbw" },
        { 0xF8, "psubb" }, { 0xF9, "psubw" }, { 0xFA, "psubd" }, { 0xFB, "psubq" },
        { 0xFC, "paddb" }, { 0xFD, "paddw" }, { 0xFE, "paddd" },
    };
    /* floating point: none (ps), 66 (pd), F3 (ss), F2 (sd) */
    static const struct { uint8_t op; const char *n; int ib; } fa[] = {
        { 0x51, "sqrt", 0 }, { 0x58, "add", 0 }, { 0x59, "mul", 0 }, { 0x5C, "sub", 0 },
        { 0x5D, "min", 0 }, { 0x5E, "div", 0 }, { 0x5F, "max", 0 }, { 0xC2, "cmp", 1 },
    };
    static const char *fx[4] = { "ps", "pd", "ss", "sd" };
    static const char *pf[4] = { "", "66 ", "F3 ", "F2 " };
    char n[64], e[64];
    unsigned i, k;
    for (i = 0; i < sizeof pi / sizeof pi[0]; i++) {
        snprintf(n, sizeof n, "%s mm", pi[i].n); snprintf(e, sizeof e, "0F %02X /r", pi[i].op);
        add(n, e, 1, K_SIMD, SD_INT | SO_MMX, 0);
        snprintf(n, sizeof n, "%s xmm", pi[i].n); snprintf(e, sizeof e, "66 0F %02X /r", pi[i].op);
        add(n, e, 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    }
    add("punpcklqdq", "66 0F 6C /r", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("punpckhqdq", "66 0F 6D /r", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    for (k = 0; k < 2; k++) {
        const char *x = k ? "xmm" : "mm", *p = k ? "66 " : "";
        int sub = k ? SD_INT : SD_INT | SO_MMX;
        snprintf(n, sizeof n, "psrlw %s,ib", x); snprintf(e, sizeof e, "%s0F 71 /2R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psraw %s,ib", x); snprintf(e, sizeof e, "%s0F 71 /4R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psllw %s,ib", x); snprintf(e, sizeof e, "%s0F 71 /6R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psrld %s,ib", x); snprintf(e, sizeof e, "%s0F 72 /2R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psrad %s,ib", x); snprintf(e, sizeof e, "%s0F 72 /4R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "pslld %s,ib", x); snprintf(e, sizeof e, "%s0F 72 /6R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psrlq %s,ib", x); snprintf(e, sizeof e, "%s0F 73 /2R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "psllq %s,ib", x); snprintf(e, sizeof e, "%s0F 73 /6R ib", p); add(n, e, 1, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "pshuf%s", k ? "d" : "w"); snprintf(e, sizeof e, "%s0F 70 /r ib", p);
        add(n, e, 1, K_SIMD, k ? SD_INT | SO_ALIGN : sub, 0);
        snprintf(n, sizeof n, "pextrw %s", x); snprintf(e, sizeof e, "%s0F C5 /rR ib", p); add(n, e, 4, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "pinsrw %s", x); snprintf(e, sizeof e, "%s0F C4 /r ib", p); add(n, e, 4, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "pmovmskb %s", x); snprintf(e, sizeof e, "%s0F D7 /rR", p); add(n, e, 4, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "movd %s,r/m32", x); snprintf(e, sizeof e, "%s0F 6E /r", p); add(n, e, 4, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "movd r/m32,%s", x); snprintf(e, sizeof e, "%s0F 7E /r", p); add(n, e, 4, K_SIMD, sub, 0);
        snprintf(n, sizeof n, "maskmov %s", x); snprintf(e, sizeof e, "%s0F F7 /rR", p); add(n, e, 1, K_SIMD, sub | SO_EDI, 0);
    }
    add("psrldq", "66 0F 73 /3R ib", 1, K_SIMD, SD_INT, 0);
    add("pslldq", "66 0F 73 /7R ib", 1, K_SIMD, SD_INT, 0);
    add("pshufhw", "F3 0F 70 /r ib", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("pshuflw", "F2 0F 70 /r ib", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("emms", "0F 77", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("movq mm,mm/m64", "0F 6F /r", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("movq mm/m64,mm", "0F 7F /r", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("movntq", "0F E7 /rM", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("movdqa load", "66 0F 6F /r", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("movdqa store", "66 0F 7F /r", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("movdqu load", "F3 0F 6F /r", 1, K_SIMD, SD_INT, 0);
    add("movdqu store", "F3 0F 7F /r", 1, K_SIMD, SD_INT, 0);
    add("movntdq", "66 0F E7 /rM", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("movnti", "0F C3 /rM", 4, K_SIMD, SD_INT, 0);
    add("movq xmm,xmm/m64", "F3 0F 7E /r", 1, K_SIMD, SD_INT, 0);
    add("movq xmm/m64,xmm", "66 0F D6 /r", 1, K_SIMD, SD_INT, 0);
    add("movq2dq", "F3 0F D6 /rR", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("movdq2q", "F2 0F D6 /rR", 1, K_SIMD, SD_INT | SO_MMX, 0);
    for (k = 0; k < 4; k++) {
        int dom = (k == 1 || k == 3) ? SD_PD : SD_PS, al = k < 2 ? SO_ALIGN : 0;
        for (i = 0; i < sizeof fa / sizeof fa[0]; i++) {
            snprintf(n, sizeof n, "%s%s", fa[i].n, fx[k]);
            snprintf(e, sizeof e, "%s0F %02X /r%s", pf[k], fa[i].op, fa[i].ib ? " ib" : "");
            add(n, e, 1, K_SIMD, dom | al, 0);
        }
        snprintf(n, sizeof n, "mov%s load", k < 2 ? (k ? "upd" : "ups") : fx[k]);
        snprintf(e, sizeof e, "%s0F 10 /r", pf[k]); add(n, e, 1, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "mov%s store", k < 2 ? (k ? "upd" : "ups") : fx[k]);
        snprintf(e, sizeof e, "%s0F 11 /r", pf[k]); add(n, e, 1, K_SIMD, dom, 0);
    }
    add("rcpps", "0F 53 /r", 1, K_SIMD, SD_PS | SO_ALIGN | SO_TOL, 0);
    add("rcpss", "F3 0F 53 /r", 1, K_SIMD, SD_PS | SO_TOL, 0);
    add("rsqrtps", "0F 52 /r", 1, K_SIMD, SD_PS | SO_ALIGN | SO_TOL, 0);
    add("rsqrtss", "F3 0F 52 /r", 1, K_SIMD, SD_PS | SO_TOL, 0);
    for (k = 0; k < 2; k++) {
        const char *x = k ? "pd" : "ps", *p = k ? "66 " : "";
        int dom = k ? SD_PD : SD_PS;
        snprintf(n, sizeof n, "and%s", x); snprintf(e, sizeof e, "%s0F 54 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "andn%s", x); snprintf(e, sizeof e, "%s0F 55 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "or%s", x); snprintf(e, sizeof e, "%s0F 56 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "xor%s", x); snprintf(e, sizeof e, "%s0F 57 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "unpckl%s", x); snprintf(e, sizeof e, "%s0F 14 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "unpckh%s", x); snprintf(e, sizeof e, "%s0F 15 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "shuf%s", x); snprintf(e, sizeof e, "%s0F C6 /r ib", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "movmsk%s", x); snprintf(e, sizeof e, "%s0F 50 /rR", p); add(n, e, 4, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "movap%s load", x + 1); snprintf(e, sizeof e, "%s0F 28 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "movap%s store", x + 1); snprintf(e, sizeof e, "%s0F 29 /r", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "movntp%s", x + 1); snprintf(e, sizeof e, "%s0F 2B /rM", p); add(n, e, 1, K_SIMD, dom | SO_ALIGN, 0);
        snprintf(n, sizeof n, "movlp%s load", x + 1); snprintf(e, sizeof e, "%s0F 12 /r%s", p, k ? "M" : ""); add(n, e, 1, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "movhp%s load", x + 1); snprintf(e, sizeof e, "%s0F 16 /r%s", p, k ? "M" : ""); add(n, e, 1, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "movlp%s store", x + 1); snprintf(e, sizeof e, "%s0F 13 /rM", p); add(n, e, 1, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "movhp%s store", x + 1); snprintf(e, sizeof e, "%s0F 17 /rM", p); add(n, e, 1, K_SIMD, dom, 0);
        snprintf(n, sizeof n, "comis%s", k ? "d" : "s"); snprintf(e, sizeof e, "%s0F 2F /r", p); add(n, e, 1, K_SIMD, dom, F_ALL);
        snprintf(n, sizeof n, "ucomis%s", k ? "d" : "s"); snprintf(e, sizeof e, "%s0F 2E /r", p); add(n, e, 1, K_SIMD, dom, F_ALL);
    }
    add("cvtpi2ps", "0F 2A /r", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("cvtpi2pd", "66 0F 2A /r", 1, K_SIMD, SD_INT | SO_MMX, 0);
    add("cvtsi2ss", "F3 0F 2A /r", 4, K_SIMD, SD_INT, 0);
    add("cvtsi2sd", "F2 0F 2A /r", 4, K_SIMD, SD_INT, 0);
    add("cvttps2pi", "0F 2C /r", 1, K_SIMD, SD_PS | SO_MMX, 0);
    add("cvtps2pi", "0F 2D /r", 1, K_SIMD, SD_PS | SO_MMX, 0);
    add("cvttpd2pi", "66 0F 2C /r", 1, K_SIMD, SD_PD | SO_MMX | SO_ALIGN, 0);
    add("cvtpd2pi", "66 0F 2D /r", 1, K_SIMD, SD_PD | SO_MMX | SO_ALIGN, 0);
    add("cvttss2si", "F3 0F 2C /r", 4, K_SIMD, SD_PS, 0);
    add("cvtss2si", "F3 0F 2D /r", 4, K_SIMD, SD_PS, 0);
    add("cvttsd2si", "F2 0F 2C /r", 4, K_SIMD, SD_PD, 0);
    add("cvtsd2si", "F2 0F 2D /r", 4, K_SIMD, SD_PD, 0);
    add("cvtps2pd", "0F 5A /r", 1, K_SIMD, SD_PS, 0);
    add("cvtpd2ps", "66 0F 5A /r", 1, K_SIMD, SD_PD | SO_ALIGN, 0);
    add("cvtss2sd", "F3 0F 5A /r", 1, K_SIMD, SD_PS, 0);
    add("cvtsd2ss", "F2 0F 5A /r", 1, K_SIMD, SD_PD, 0);
    add("cvtdq2ps", "0F 5B /r", 1, K_SIMD, SD_INT | SO_ALIGN, 0);
    add("cvtps2dq", "66 0F 5B /r", 1, K_SIMD, SD_PS | SO_ALIGN, 0);
    add("cvttps2dq", "F3 0F 5B /r", 1, K_SIMD, SD_PS | SO_ALIGN, 0);
    add("cvttpd2dq", "66 0F E6 /r", 1, K_SIMD, SD_PD | SO_ALIGN, 0);
    add("cvtdq2pd", "F3 0F E6 /r", 1, K_SIMD, SD_INT, 0);
    add("cvtpd2dq", "F2 0F E6 /r", 1, K_SIMD, SD_PD | SO_ALIGN, 0);
}

int spec_template_count(void) { if (nT < 0) build(); return nT; }
const char *spec_template_name(int t) { if (nT < 0) build(); return T[t].name; }

/* ---- random numbers ------------------------------------------------------ */

static uint32_t rnd(uint64_t *s)
{
    uint64_t x = *s;
    x ^= x << 13; x ^= x >> 7; x ^= x << 17;
    *s = x;
    return (uint32_t)(x >> 32);
}

/* A value biased towards the edges that break arithmetic. */
static uint32_t rval(uint64_t *s)
{
    static const uint32_t edge[] = {
        0, 1, 2, 0xFFFFFFFFu, 0x7FFFFFFFu, 0x80000000u, 0x7Fu, 0x80u, 0xFFu,
        0x7FFFu, 0x8000u, 0xFFFFu, 0x0Fu, 0x10u, 0x99u, 0xFFFFFF80u, 0xFFFF8000u
    };
    uint32_t k = rnd(s) % 8, v;
    switch (k) {
    case 0: case 1: v = edge[rnd(s) % (sizeof edge / sizeof edge[0])]; break;
    case 2: v = rnd(s) & 0xFF; break;
    case 3: v = rnd(s) & 0xFFFF; break;
    default: v = rnd(s); break;
    }
    if (k < 2 && (rnd(s) & 3) == 0) v ^= rnd(s) & 0xFFFF0000u;   /* noise above the edge */
    return v;
}

/* ---- generation ---------------------------------------------------------- */

typedef struct {
    spec_case *c;
    const tmpl *t;
    uint64_t *rng;
    uint32_t reserved;   /* registers the addressing code must not touch */
    int count;           /* shift count chosen by "ic", or -1 */
    int modrm_reg;       /* reg field used, or -1 */
    int modrm_rm;        /* rm register for register forms, or -1 */
    int mem;             /* 1 when the ModRM operand is memory */
    uint32_t target;     /* memory operand address */
} gen_t;

static void emit(gen_t *g, uint32_t b) { if (g->c->len < 15) g->c->insn[g->c->len++] = (uint8_t)b; }
static void emit16(gen_t *g, uint32_t v) { emit(g, v); emit(g, v >> 8); }
static void emit32(gen_t *g, uint32_t v) { emit16(g, v); emit16(g, v >> 16); }

/* A register number for an operand. ESP is never picked for 16/32-bit
 * operands so the stack pointer always stays inside the scratch region. */
static int pick_reg(gen_t *g)
{
    int r;
    for (;;) {
        r = (int)(rnd(g->rng) % 8);
        if (g->t->osz >= 2 && r == 4) continue;
        return r;
    }
}

static int pick_addr_reg(gen_t *g, int avoid)
{
    int tries;
    for (tries = 0; tries < 64; tries++) {
        int r = (int)(rnd(g->rng) % 8);
        if (r == 4 || r == avoid || (g->reserved >> r) & 1) continue;
        return r;
    }
    return -1;
}

static void gen_modrm(gen_t *g, int regfield, int force)
{
    spec_case *c = g->c;
    int reg = regfield >= 0 ? regfield : pick_reg(g);
    int mem = force == 'M' ? 1 : force == 'R' ? 0 : (int)(rnd(g->rng) & 1);
    g->modrm_reg = reg;
    if (g->t->kind == K_BTR) g->reserved |= 1u << reg;
    if (!mem) {
        int rm = pick_reg(g);
        g->mem = 0;
        g->modrm_rm = rm;
        emit(g, 0xC0u | (unsigned)reg << 3 | (unsigned)rm);
        return;
    }
    g->mem = 1;
    g->modrm_rm = -1;
    {
        uint32_t target = SPEC_DATA_LO + 8 + rnd(g->rng) % 41;
        if (g->t->kind == K_SIMD && (g->t->sub & SO_ALIGN))
            target = SPEC_DATA_LO + 16 * (1 + rnd(g->rng) % 3) + (rnd(g->rng) % 32 == 0 ? 4 : 0);
        int form = (int)(rnd(g->rng) % 5);
        int base = -1, index = -1, scale = 0, mod = 0;
        uint32_t idxv = 0, disp;
        g->target = target;
        if (form >= 1) base = pick_addr_reg(g, -1);
        if (base < 0) form = 0;
        if (form == 4) {                      /* SIB: maybe an index, maybe ESP base */
            if (rnd(g->rng) % 3 == 0) base = 4;
            if (rnd(g->rng) & 1) {
                index = pick_addr_reg(g, base);
                scale = (int)(rnd(g->rng) % 4);
                idxv = rnd(g->rng) % 8;
                if (index >= 0) c->regs[index] = idxv;
                else idxv = 0;
            }
            if (rnd(g->rng) % 4 == 0 && base != 4) base = -2;   /* no base: disp32 */
        }
        /* pick mod: 0 none, 1 disp8, 2 disp32 */
        mod = (int)(rnd(g->rng) % 3);
        if (form == 0) mod = 0;
        if (base == 5 && mod == 0) mod = 1;          /* [ebp] needs a displacement */
        if (base == 4) mod = 2;                      /* ESP is fixed: reach target via disp32 */
        if (base == -2) mod = 0;
        disp = mod == 1 ? (uint32_t)(int32_t)(int8_t)rnd(g->rng) : mod == 2 ? rnd(g->rng) : 0;

        if (form == 0) {                              /* [disp32] */
            emit(g, 0x00u | (unsigned)reg << 3 | 5u);
            emit32(g, target);
            return;
        }
        if (base == 4) disp = target - SPEC_ESP0 - (idxv << scale);
        else if (base == -2) disp = target - (idxv << scale);
        else c->regs[base] = target - disp - (idxv << scale);

        if (form == 4) {
            unsigned sib_base = base == -2 ? 5u : (unsigned)base;
            unsigned sib_index = index >= 0 ? (unsigned)index : 4u;
            emit(g, (unsigned)mod << 6 | (unsigned)reg << 3 | 4u);
            emit(g, (unsigned)scale << 6 | sib_index << 3 | sib_base);
            if (base == -2) emit32(g, disp);
            else if (mod == 1) emit(g, disp);
            else if (mod == 2) emit32(g, disp);
        } else {
            emit(g, (unsigned)mod << 6 | (unsigned)reg << 3 | (unsigned)base);
            if (mod == 1) emit(g, disp);
            else if (mod == 2) emit32(g, disp);
        }
    }
}

static int hexval(char ch)
{
    if (ch >= '0' && ch <= '9') return ch - '0';
    if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
    if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
    return -1;
}

static uint32_t imm_for(gen_t *g, int bytes)
{
    uint32_t v = rval(g->rng);
    if (bytes == 1) v &= 0xFF;
    else if (bytes == 2) v &= 0xFFFF;
    return v;
}

static void encode(gen_t *g)
{
    const char *p = g->t->enc;
    char tok[16];
    while (*p) {
        int n = 0;
        while (*p == ' ') p++;
        while (*p && *p != ' ' && n < 15) tok[n++] = *p++;
        tok[n] = 0;
        if (n == 0) break;
        if (n == 2 && hexval(tok[0]) >= 0 && hexval(tok[1]) >= 0) {
            emit(g, (uint32_t)(hexval(tok[0]) << 4 | hexval(tok[1])));
        } else if (!strcmp(tok, "+f")) {
            g->modrm_rm = (int)(rnd(g->rng) % 8);
            g->c->insn[g->c->len - 1] = (uint8_t)(g->c->insn[g->c->len - 1] + g->modrm_rm);
        } else if (!strcmp(tok, "+r")) {
            int r = pick_reg(g);
            g->modrm_rm = r;
            g->c->insn[g->c->len - 1] = (uint8_t)(g->c->insn[g->c->len - 1] + r);
        } else if (tok[0] == '/') {
            int force = (tok[2] == 'M' || tok[2] == 'R') ? tok[2] : 0;
            gen_modrm(g, tok[1] == 'r' ? -1 : tok[1] - '0', force);
        } else if (!strcmp(tok, "ib")) {
            emit(g, imm_for(g, 1));
        } else if (!strcmp(tok, "iw")) {
            emit16(g, imm_for(g, 2));
        } else if (!strcmp(tok, "id")) {
            emit32(g, imm_for(g, 4));
        } else if (!strcmp(tok, "iz")) {
            if (g->t->osz == 2) emit16(g, imm_for(g, 2)); else emit32(g, imm_for(g, 4));
        } else if (!strcmp(tok, "ic")) {
            g->count = (int)(rnd(g->rng) % 41);
            if (g->t->kind == K_SHLD && g->t->osz == 2) g->count %= 17;
            emit(g, (uint32_t)g->count);
        } else if (!strcmp(tok, "rel8")) {
            emit(g, rnd(g->rng));
        } else if (!strcmp(tok, "rel32")) {
            emit32(g, rnd(g->rng) % 2 ? rnd(g->rng) : (uint32_t)(int32_t)(int16_t)rnd(g->rng));
        } else if (!strcmp(tok, "moffs")) {
            emit32(g, SPEC_DATA_LO + 8 + rnd(g->rng) % 41);
        } else if (!strcmp(tok, "rimm")) {
            emit16(g, rnd(g->rng) % 0x100);
        } else if (!strcmp(tok, "eimm")) {
            emit16(g, rnd(g->rng) % 64);
            emit(g, rnd(g->rng) % 4);
        }
    }
}

static uint32_t rd_data32(const spec_case *c, uint32_t addr)
{
    uint32_t o = addr - SPEC_DATA_LO, v = 0;
    int i;
    for (i = 0; i < 4; i++) v |= (uint32_t)c->data[o + (uint32_t)i] << (8 * i);
    return v;
}

/* Value of the rm operand as the instruction will read it. */
static uint32_t rm_value(const gen_t *g, int bytes)
{
    const spec_case *c = g->c;
    uint32_t v;
    if (g->mem) v = rd_data32(c, g->target);
    else if (bytes == 1) v = (c->regs[g->modrm_rm & 3] >> ((g->modrm_rm & 4) << 1)) & 0xFF;
    else v = c->regs[g->modrm_rm];
    if (bytes == 1) v &= 0xFF; else if (bytes == 2) v &= 0xFFFF;
    return v;
}

static uint32_t shift_mask(int sub, int bits, int count)
{
    uint32_t m;
    count &= 31;
    if (count == 0) return F_ALL;
    if (sub < 4) {                                   /* rotates touch CF, OF only */
        m = F_ALL;
        if (count != 1) m &= ~F_OF;
        return m;
    }
    m = F_CF | F_SZP;
    if (count == 1) m |= F_OF;
    if ((sub == 4 || sub == 5 || sub == 6) && count >= bits) m &= ~F_CF;
    return m;
}

/* ---- x87 state ----------------------------------------------------------- */

void spec_fx_default(uint8_t fx[SPEC_FX_SIZE])
{
    memset(fx, 0, SPEC_FX_SIZE);
    fx[0] = 0x7F; fx[1] = 0x03;          /* FCW 0x037F */
    fx[24] = 0x80; fx[25] = 0x1F;        /* MXCSR 0x1F80 */
}

static void put_le(uint8_t *p, uint64_t v, int n)
{
    int i;
    for (i = 0; i < n; i++) p[i] = (uint8_t)(v >> (8 * i));
}

/* A random extended value for an operand domain (see FD_*). */
static void fp_value(uint64_t *rng, int dom, uint64_t *m, uint16_t *se)
{
    unsigned k = rnd(rng) % 100;
    int sign = (int)(rnd(rng) & 1);
    int32_t e;
    uint64_t sig = ((uint64_t)rnd(rng) << 32 | rnd(rng)) | 0x8000000000000000ull;
    if (rnd(rng) % 4 == 0) sig &= 0xFFFFFF0000000000ull;       /* short: exact in float */
    if (k < 9) {
        switch (k) {
        case 0: case 1: e = 0; sig = 0; break;                       /* zero */
        case 2: e = 0x7FFF; sig = 0x8000000000000000ull; break;      /* infinity */
        case 3: e = 0x7FFF; sig |= 0x4000000000000000ull; break;     /* QNaN */
        case 4: e = 0x7FFF; sig &= ~0x4000000000000000ull; if (!(sig << 1)) sig |= 1; break; /* SNaN */
        case 5: e = 0; sig >>= 1 + rnd(rng) % 40; break;             /* denormal */
        case 6: e = 1 + (int32_t)(rnd(rng) % 30); break;             /* tiny */
        case 7: e = 0x7FFE - (int32_t)(rnd(rng) % 30); break;        /* huge */
        default: e = 0x3FFF; sig = 0x8000000000000000ull; break;     /* one */
        }
    } else {
        switch (dom) {
        case FD_TRIG: e = 0x3FFF + (int32_t)(rnd(rng) % 30) - 20; if (k == 99) e = 0x3FFF + 64; break;
        case FD_POS: sign = 0; e = 0x3FFF + (int32_t)(rnd(rng) % 80) - 40; break;
        case FD_UNIT: e = 0x3FFF - 1 - (int32_t)(rnd(rng) % 40); break;
        case FD_SMALL: e = 0x3FFF - 3 - (int32_t)(rnd(rng) % 40); break;
        case FD_FULL: e = 0x3FFF + (int32_t)(rnd(rng) % 72) - 6; break;
        default: e = 0x3FFF + (int32_t)(rnd(rng) % 128) - 64; break;
        }
    }
    *m = sig;
    *se = (uint16_t)((sign << 15) | (e & 0x7FFF));
}

/* A memory operand value of the given type. */
static void fp_mem(uint64_t *rng, int type, uint8_t *p)
{
    unsigned k = rnd(rng) % 100;
    uint64_t r = (uint64_t)rnd(rng) << 32 | rnd(rng);
    switch (type) {
    case FM_F32: {
        uint32_t v = (uint32_t)r & 0x807FFFFFu;
        uint32_t ex = k < 5 ? 0 : k < 8 ? 0xFF : 127 + rnd(rng) % 60 - 30;
        if (k < 2) v &= 0x80000000u;
        if (k >= 5 && k < 6) v &= 0x80000000u;
        put_le(p, v | ex << 23, 4);
        break;
    }
    case FM_F64: {
        uint64_t v = r & 0x800FFFFFFFFFFFFFull;
        uint64_t ex = k < 5 ? 0 : k < 8 ? 0x7FF : 1023 + rnd(rng) % 120 - 60;
        if (k < 2) v &= 0x8000000000000000ull;
        if (k >= 5 && k < 6) v &= 0x8000000000000000ull;
        put_le(p, v | ex << 52, 8);
        break;
    }
    case FM_F80: {
        uint64_t m; uint16_t se;
        fp_value(rng, FD_ANY, &m, &se);
        put_le(p, m, 8); put_le(p + 8, se, 2);
        break;
    }
    case FM_I16: put_le(p, rval(rng), 2); break;
    case FM_I32: put_le(p, rval(rng), 4); break;
    case FM_I64: put_le(p, (uint64_t)rval(rng) << 32 | rval(rng), 8); break;
    default: {
        int i;
        for (i = 0; i < 9; i++) p[i] = (uint8_t)((rnd(rng) % 10) << 4 | (rnd(rng) % 10));
        p[9] = (uint8_t)(rnd(rng) & 0x80);
        break;
    }
    }
}

static void make_fpu(gen_t *g, const tmpl *tp)
{
    spec_case *c = g->c;
    uint64_t *rng = g->rng;
    int dom = tp->sub & 0xF0, mtype = tp->sub & 0x0F;
    unsigned top = rnd(rng) % 8, depth, i, abridged = 0;
    uint64_t m[8];
    uint16_t se[8], fsw;
    static const unsigned pcs[3] = { 0, 2, 3 };
    depth = rnd(rng) % 10 < 8 ? 2 + rnd(rng) % 7 : rnd(rng) % 3;
    for (i = 0; i < 8; i++) fp_value(rng, i < 2 ? dom : FD_ANY, &m[i], &se[i]);
    if (dom == FD_PREM && (se[0] & 0x7FFF) > 70 && (se[0] & 0x7FFF) < 0x7FFF && rnd(rng) % 8) {
        se[1] = (uint16_t)((se[1] & 0x8000) | ((se[0] & 0x7FFF) - rnd(rng) % 64));
        m[1] |= 0x8000000000000000ull;
    }
    if ((tp->sub & FO_CC) && g->modrm_rm > 0 && rnd(rng) % 4 == 0) {
        m[g->modrm_rm] = m[0]; se[g->modrm_rm] = se[0];
    }
    for (i = 0; i < depth; i++) abridged |= 1u << ((top + i) & 7);
    fsw = (uint16_t)((rnd(rng) & 0x007F) | (rnd(rng) & 0x4700) | top << 11);
    spec_fx_default(c->fx);
    put_le(c->fx + 0, 0x007Fu | pcs[rnd(rng) % 3] << 8 | (rnd(rng) % 4) << 10, 2);
    put_le(c->fx + 2, fsw, 2);
    c->fx[4] = (uint8_t)abridged;
    for (i = 0; i < 8; i++) {
        put_le(c->fx + 32 + 16 * i, m[i], 8);
        put_le(c->fx + 40 + 16 * i, se[i], 2);
    }
    for (i = 160; i < SPEC_FX_SIZE; i++) c->fx[i] = (uint8_t)rnd(rng);
    if (g->mem && mtype != FM_NONE) {
        uint32_t off = g->target - SPEC_DATA_LO;
        if (!strcmp(tp->name, "fldcw"))
            put_le(&c->data[off], 0x007Fu | pcs[rnd(rng) % 3] << 8 | (rnd(rng) % 4) << 10 | (rnd(rng) & 0x1000) |
                   (rnd(rng) & 0xE080u) /* bits the x87 does not keep */, 2);
        else fp_mem(rng, mtype, &c->data[off]);
    }
    c->fp = 1;
    c->fswmask = 0xFFFF;
    if (!(tp->sub & FO_CC)) c->fswmask &= (uint16_t)~0x4500u;
    if (tp->sub & FO_TOL) { c->fswmask = (uint16_t)~0x4300u; c->fpcmp = SPEC_FP_TOL; }
    if (tp->sub & FO_NOC1) c->fswmask &= (uint16_t)~0x0200u;
}

/* An IEEE value biased towards the edges: zeros, denormals, infinities,
 * NaNs, the ends of the normal range, and integers. */
static uint64_t sse_value(uint64_t *rng, int dbl)
{
    unsigned k = rnd(rng) % 100, eb = dbl ? 11 : 8, mb = dbl ? 52 : 23;
    uint64_t r = (uint64_t)rnd(rng) << 32 | rnd(rng), emax = (1ull << eb) - 1, bias = emax >> 1;
    uint64_t sign = (r >> 63) << (eb + mb), m = r & ((1ull << mb) - 1), ex;
    if (k < 6) return sign;                                      /* zero */
    if (k < 14) return sign | m;                                 /* denormal */
    if (k < 18) return sign | emax << mb;                        /* infinity */
    if (k < 26) return sign | emax << mb | (m ? m : 1);          /* NaN, quiet or signalling */
    if (k < 32) ex = 1 + rnd(rng) % 3;                           /* bottom of the normal range */
    else if (k < 38) ex = emax - 1 - rnd(rng) % 3;               /* top */
    else if (k < 48) {                                           /* small integers and halves */
        int32_t v = (int32_t)(rnd(rng) % 2001) - 1000;
        double d = (rnd(rng) & 1) ? v + 0.5 : v;
        float f = (float)d;
        uint64_t bits = 0;
        if (dbl) memcpy(&bits, &d, 8);
        else { uint32_t b32; memcpy(&b32, &f, 4); bits = b32; }
        return bits;
    } else ex = bias + rnd(rng) % 80 - 40;
    return sign | ex << mb | m;
}

static void sse_fill(uint64_t *rng, int dom, uint8_t *p, unsigned n)
{
    unsigned i;
    for (i = 0; i < n; ) {
        if (dom == SD_PS) { put_le(p + i, sse_value(rng, 0), 4); i += 4; }
        else if (dom == SD_PD) { put_le(p + i, sse_value(rng, 1), 8); i += 8; }
        else {
            unsigned k = rnd(rng) % 8;
            uint32_t v = k == 0 ? 0 : k == 1 ? 0xFFFFFFFFu : k == 2 ? 0x80008000u : k == 3 ? 0x7FFF7FFFu : rval(rng);
            if (k == 4) v = rnd(rng) % 70;                       /* shift counts */
            put_le(p + i, v, 4);
            i += 4;
        }
    }
}

static void make_simd(gen_t *g, const tmpl *tp)
{
    spec_case *c = g->c;
    uint64_t *rng = g->rng;
    int dom = tp->sub & 0x0F;
    unsigned i, mx;
    spec_fx_default(c->fx);
    /* MXCSR: rounding, DAZ and FTZ, usually every exception masked */
    mx = (rnd(rng) & 0x3F) | (rnd(rng) % 4) << 13 | 0x1F80u;
    if (rnd(rng) % 4 == 0) mx |= 0x40;
    if (rnd(rng) % 4 == 0) mx |= 0x8000;
    if (rnd(rng) % 8 == 0) mx &= ~((rnd(rng) & 0x3F) << 7);
    put_le(c->fx + 24, mx, 4);
    sse_fill(rng, dom, c->fx + 160, 128);
    if (tp->sub & SO_MMX) {
        unsigned top = rnd(rng) % 8;
        put_le(c->fx + 2, (rnd(rng) & 0x4700) | top << 11, 2);
        c->fx[4] = (uint8_t)rnd(rng);
        for (i = 0; i < 8; i++) {
            sse_fill(rng, dom == SD_INT ? SD_INT : SD_PS, c->fx + 32 + 16 * i, 8);
            put_le(c->fx + 40 + 16 * i, rnd(rng) % 2 ? 0xFFFF : rnd(rng), 2);
        }
    }
    sse_fill(rng, dom, c->data, SPEC_DATA_WIN);
    if (tp->sub & SO_EDI) c->regs[7] = SPEC_DATA_LO + 8 + rnd(rng) % 40;
    c->fp = 1;
    c->fswmask = 0xFFFF;
    c->flagmask = F_ALL;            /* only comiss/ucomiss change them */
    if (tp->sub & SO_TOL) c->fpcmp = SPEC_FP_TOL_PS;
}

void spec_make(int t, uint64_t *rng, spec_case *c)
{
    gen_t g;
    const tmpl *tp;
    int i;
    if (nT < 0) build();
    tp = &T[t];
    memset(c, 0, sizeof *c);
    snprintf(c->name, sizeof c->name, "%s", tp->name);
    for (i = 0; i < 8; i++) c->regs[i] = rval(rng);
    c->regs[4] = SPEC_ESP0;
    c->eflags = (rnd(rng) & (F_ALL | 0x400u)) | 0x202u;
    for (i = 0; i < (int)SPEC_DATA_WIN; i += 4) {
        uint32_t v = rval(rng);
        memcpy(&c->data[i], &v, 4);
    }
    for (i = 0; i < (int)SPEC_STACK_WIN; i += 4) {
        uint32_t v = rnd(rng);
        memcpy(&c->stack[i], &v, 4);
    }
    c->flagmask = tp->flags;
    c->regmask = 0xFF;

    g.c = c; g.t = tp; g.rng = rng; g.reserved = 1u << 4;
    g.count = -1; g.modrm_reg = -1; g.modrm_rm = -1; g.mem = 0; g.target = 0;

    switch (tp->kind) {
    case K_SHIFT_CL: case K_SHLD_CL:
        g.reserved |= 1u << 1;
        c->regs[1] = (c->regs[1] & ~0xFFu) | (rnd(rng) % 41);
        if (tp->kind == K_SHLD_CL && tp->osz == 2) c->regs[1] = (c->regs[1] & ~0xFFu) | (rnd(rng) % 17);
        break;
    case K_DIV:
        g.reserved |= (1u << 0) | (1u << 2);
        if (rnd(rng) & 1) {                      /* keep the quotient in range */
            if (tp->osz == 1) c->regs[0] = (c->regs[0] & ~0xFF00u) | ((rnd(rng) % 4) << 8);
            else c->regs[2] = rnd(rng) % 4;
        }
        break;
    case K_STR:
        g.reserved |= (1u << 1) | (1u << 6) | (1u << 7);
        c->regs[6] = SPEC_DATA_LO + 16 + rnd(rng) % 17;
        c->regs[7] = SPEC_DATA_LO + 16 + rnd(rng) % 17;
        c->regs[1] = rnd(rng) % 5;
        if (rnd(rng) % 4 == 0) {                 /* make some compares match */
            memcpy(&c->data[c->regs[7] - SPEC_DATA_LO], &c->data[c->regs[6] - SPEC_DATA_LO], 8);
            if (rnd(rng) & 1) c->regs[0] = rd_data32(c, c->regs[7]);
        }
        break;
    case K_POPF: {
        uint32_t v = (rnd(rng) & (F_ALL | 0x400u)) | 0x302u;   /* TF stays set */
        /* ID can be toggled freely. NT is left clear: with NT set, the
         * return from the trap handler faults on Windows. */
        if (tp->osz == 4) v |= rnd(rng) & 0x00200000u;
        memcpy(&c->stack[64], &v, 4);
        break;
    }
    case K_ENTER:
        g.reserved |= 1u << 5;
        c->regs[5] = SPEC_STACK_LO + 64 + rnd(rng) % 56;
        break;
    case K_LEAVE:
        g.reserved |= 1u << 5;
        c->regs[5] = SPEC_STACK_LO + 40 + rnd(rng) % 80;
        break;
    case K_CMPX:
        g.reserved |= 1u << 0;
        break;
    case K_CMPX8B:
        g.reserved |= 0x0Fu;
        break;
    case K_XLAT:
        g.reserved |= (1u << 0) | (1u << 3);
        c->regs[3] = SPEC_DATA_LO + rnd(rng) % 32;
        c->regs[0] = (c->regs[0] & ~0xFFu) | (rnd(rng) % 32);
        break;
    case K_LOOP:
        g.reserved |= 1u << 1;
        if (rnd(rng) & 1) c->regs[1] = rnd(rng) % 3;
        else if (rnd(rng) & 1) c->regs[1] = 0x10000u + rnd(rng) % 2;
        break;
    default:
        break;
    }

    encode(&g);

    switch (tp->kind) {
    case K_SHIFT: {
        int cnt = g.count >= 0 ? g.count : 1;
        c->flagmask = shift_mask(tp->sub, tp->osz * 8, cnt);
        break;
    }
    case K_SHIFT_CL:
        c->flagmask = shift_mask(tp->sub, tp->osz * 8, (int)(c->regs[1] & 0xFF));
        break;
    case K_SHLD: case K_SHLD_CL: {
        int cnt = (tp->kind == K_SHLD ? g.count : (int)(c->regs[1] & 0xFF)) & 31;
        if (cnt == 0) c->flagmask = F_ALL;
        else c->flagmask = F_CF | F_SZP | (cnt == 1 ? F_OF : 0);
        break;
    }
    case K_BTR:
        if (g.mem) {
            /* bit offsets that stay within +-8 bytes of the operand */
            int32_t off = (int32_t)(rnd(rng) % 128) - 64;
            if (tp->osz == 2) c->regs[g.modrm_reg] = (c->regs[g.modrm_reg] & 0xFFFF0000u) | ((uint32_t)off & 0xFFFF);
            else c->regs[g.modrm_reg] = (uint32_t)off;
        }
        break;
    case K_BSF:
        if (rm_value(&g, tp->osz) == 0) c->regmask &= ~(1u << g.modrm_reg);
        break;
    case K_CMPX:
        if (rnd(rng) & 1) {
            uint32_t v = rm_value(&g, tp->osz);
            if (tp->osz == 1) c->regs[0] = (c->regs[0] & ~0xFFu) | v;
            else if (tp->osz == 2) c->regs[0] = (c->regs[0] & ~0xFFFFu) | v;
            else c->regs[0] = v;
        }
        break;
    case K_CMPX8B:
        if (rnd(rng) & 1) {
            c->regs[0] = rd_data32(c, g.target);
            c->regs[2] = rd_data32(c, g.target + 4);
        }
        break;
    case K_AAM:
        if (rnd(rng) % 3 == 0) c->insn[c->len - 1] = 10;
        break;
    case K_PUSHF:
        c->fix = SPEC_FIX_PUSHF;
        break;
    case K_STR:
        if (c->insn[0] == 0xF2 || c->insn[0] == 0xF3) c->fix = SPEC_FIX_REP;
        break;
    case K_FPU:
        make_fpu(&g, tp);
        break;
    case K_SIMD:
        make_simd(&g, tp);
        break;
    default:
        break;
    }
    if (!c->fp) spec_fx_default(c->fx);
}
