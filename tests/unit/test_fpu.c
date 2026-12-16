/*
 * x87 and SSE units: arithmetic through memory, environment save and
 * restore, deferred x87 exceptions, stack faults, SSE faults. The instruction-level checks
 * against real CPUs are in tests/insn.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#if !defined(_WIN32)
#  define _POSIX_C_SOURCE 200112L   /* setenv */
#endif
#include "b32test.h"
#include "env.h"
#include "progs.h"

#include <stdlib.h>
#include <string.h>

static void put_double(env *e, uint32_t a, double d)
{
    b32_mem_write(e->m, a, &d, 8);
}

static double get_double(env *e, uint32_t a)
{
    double d = 0;
    b32_mem_read(e->m, a, &d, 8);
    return d;
}

static unsigned rd16(env *e, uint32_t a) { return env_rd32(e, a) & 0xFFFF; }

static void arith(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    put_double(&e, 0x500000, 1.5);
    put_double(&e, 0x500008, 2.25);
    r = RUN(&e, prog_fpu_arith, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK(get_double(&e, 0x500010) == 3.75);
    CHECK_EQ(env_rd32(&e, 0x500018), 4);
    CHECK(get_double(&e, 0x500020) == 1.5);
    env_free(&e);
}

static void save_restore(void)
{
    env e; b32_exit_info i; b32_exit r;
    uint8_t fx[512];
    static const uint8_t one[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xFF, 0x3F };
    CHECK(env_init(&e));
    r = RUN(&e, prog_fpu_env, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    /* fnstenv: control, status (TOP = 7) and full tag word (only register 7 used) */
    CHECK_EQ(rd16(&e, 0x500100), 0x037F);
    CHECK_EQ(rd16(&e, 0x500104), 0x3800);
    CHECK_EQ(rd16(&e, 0x500108), 0x3FFF);
    /* fnsave stored a zero tag for register 6 (fldz) and a valid one for 7 */
    CHECK_EQ(rd16(&e, 0x500208), 0x1FFF);
    CHECK(get_double(&e, 0x500300) == 0.0);
    CHECK(get_double(&e, 0x500308) == 1.0);
    /* fxsave: abridged tag byte, MXCSR and st0 */
    CHECK_EQ(rd16(&e, 0x500400), 0x037F);
    CHECK_EQ(env_rd32(&e, 0x500404) & 0xFF, 0x80);
    CHECK_EQ(env_rd32(&e, 0x500418), 0x1F80);
    b32_mem_read(e.m, 0x500400, fx, sizeof fx);
    CHECK(memcmp(fx + 32, one, 10) == 0);
    /* the host view matches what the guest stored */
    {
        uint8_t host[512];
        b32_cpu_get_fxstate(e.c, host);
        CHECK(memcmp(host, fx, 8) == 0);
        CHECK(memcmp(host + 32, one, 10) == 0);
    }
    env_free(&e);
}

static void deferred_fault(void)
{
    env e; b32_exit_info i; b32_exit r;
    uint8_t fx[512];
    const uint16_t cw = 0x037B;
    CHECK(env_init(&e));
    b32_mem_write(e.m, 0x500000, &cw, 2);
    r = RUN(&e, prog_fpu_fault, &i);
    CHECK_EQ(r, B32_EXIT_FPU);
    CHECK_EQ(REG(&e, EAX), 1);                        /* the mov ran */
    CHECK_EQ(i.eip, PROG_ORG + 17);                   /* at the fwait */
    b32_cpu_get_fxstate(e.c, fx);
    CHECK_EQ(fx[2] & 0x84, 0x84);                     /* ZE and ES */
    CHECK_EQ(fx[3] & 0x80, 0x80);                     /* B */
    env_free(&e);
}

static void stack_overflow(void)
{
    env e; b32_exit_info i; b32_exit r;
    uint8_t v[10];
    static const uint8_t indefinite[10] = { 0, 0, 0, 0, 0, 0, 0, 0xC0, 0xFF, 0xFF };
    CHECK(env_init(&e));
    r = RUN(&e, prog_fpu_overflow, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EAX) & 0x0241, 0x0241);          /* C1 (overflow), SF, IE */
    b32_mem_read(e.m, 0x500000, v, 10);
    CHECK(memcmp(v, indefinite, 10) == 0);
    env_free(&e);
}

static void put_floats(env *e, uint32_t a, float x0, float x1, float x2, float x3)
{
    float v[4];
    v[0] = x0; v[1] = x1; v[2] = x2; v[3] = x3;
    b32_mem_write(e->m, a, v, sizeof v);
}

static void simd_basic(void)
{
    env e; b32_exit_info i; b32_exit r;
    float f[4];
    uint32_t d[4] = { 1, 2, 3, 4 };
    uint16_t w[8] = { 1, 2, 3, 0xFFFF, 10, 20, 30, 1 }, o[4];
    CHECK(env_init(&e));
    put_floats(&e, 0x500000, 1, 2, 3, 4);
    put_floats(&e, 0x500010, 10, 20, 30, 40);
    b32_mem_write(e.m, 0x500020, d, sizeof d);
    b32_mem_write(e.m, 0x500030, w, sizeof w);
    r = RUN(&e, prog_simd_basic, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    b32_mem_read(e.m, 0x500100, f, sizeof f);
    CHECK(f[0] == 11 && f[1] == 22 && f[2] == 33 && f[3] == 44);
    CHECK(get_double(&e, 0x500110) == -7.0);
    CHECK_EQ(env_rd32(&e, 0x500120), 4);
    CHECK_EQ(env_rd32(&e, 0x50012C), 1);
    b32_mem_read(e.m, 0x500130, o, sizeof o);
    CHECK(o[0] == 11 && o[1] == 22 && o[2] == 33 && o[3] == 0);   /* 0xFFFF + 1 wraps */
    {
        uint8_t fx[512];
        b32_cpu_get_fxstate(e.c, fx);
        CHECK_EQ(fx[4], 0);                       /* emms emptied the x87 stack */
    }
    env_free(&e);
}

static void simd_fault(void)
{
    env e; b32_exit_info i; b32_exit r;
    const uint32_t mx = 0x1D80;
    uint8_t fx[512];
    CHECK(env_init(&e));
    b32_mem_write(e.m, 0x500000, &mx, 4);
    put_floats(&e, 0x500010, 1, 0, 0, 0);
    r = RUN(&e, prog_simd_fault, &i);
    CHECK_EQ(r, B32_EXIT_SIMD);
    CHECK_EQ(i.eip, PROG_ORG + 18);               /* at the divss */
    b32_cpu_get_fxstate(e.c, fx);
    CHECK_EQ(fx[24] & 0x3F, 0x04);                /* ZE */
    CHECK_EQ(fx[160], 0x00);                      /* xmm0 still 1.0 */
    CHECK_EQ(fx[163], 0x3F);
    r = RUN(&e, prog_simd_align, &i);
    CHECK_EQ(r, B32_EXIT_GP);
    CHECK_EQ(i.eip, PROG_ORG);
    env_free(&e);
}

/* rcpss through each vendor model: the guest computes rcpss of 3.0 */
static void fp_models(void)
{
    static const uint8_t code[] = {
        0xF3, 0x0F, 0x10, 0x05, 0x00, 0x00, 0x50, 0x00,   /* movss xmm0, [0x500000] */
        0xF3, 0x0F, 0x53, 0xC0,                           /* rcpss xmm0, xmm0       */
        0xF3, 0x0F, 0x52, 0xC8,                           /* rsqrtss xmm1, xmm0     */
        0xCC
    };
    env e; b32_exit_info i;
    const float three = 3.0f;
    uint8_t fx[512];
    uint32_t r[2][2];
    int m;
    CHECK(env_init(&e));
    CHECK_EQ(b32_cpu_get_fp_model(e.c), B32_FPMODEL_HOST);
    b32_mem_write(e.m, 0x500000, &three, 4);
    for (m = 0; m < 2; m++) {
        b32_cpu_set_fp_model(e.c, m ? B32_FPMODEL_AMD : B32_FPMODEL_INTEL);
        CHECK_EQ(RUN(&e, code, &i), B32_EXIT_INT);
        b32_cpu_get_fxstate(e.c, fx);
        memcpy(&r[m][0], fx + 160, 4);
        memcpy(&r[m][1], fx + 176, 4);
    }
    /* what Intel and AMD CPUs return for 1/3 and 1/sqrt(rcp(3)): both within
     * 12 bits, and different */
    CHECK_EQ(r[0][0], 0x3EAAA000u);
    CHECK_EQ(r[1][0], 0x3EAAA800u);
    CHECK_EQ(r[0][1], 0x3FDDB000u);
    CHECK_EQ(r[1][1], 0x3FDDB800u);
    b32_cpu_set_fp_model(e.c, (b32_fp_model)7);                /* ignored */
    CHECK_EQ(b32_cpu_get_fp_model(e.c), B32_FPMODEL_AMD);
    env_free(&e);
}

/* The x87's last-instruction pointers as fnstenv shows them. By default
 * every non-control instruction records its address, opcode and operand
 * address. With BRIDGE32_X87_POINTERS=fault the opcode and the operand
 * address are recorded only while an x87 exception is unmasked. JIT and
 * interpreter, both settings. */
static void pointers_env(const char *v)
{
#if defined(_WIN32)
    _putenv_s("BRIDGE32_X87_POINTERS", v ? v : "");
#else
    if (v) setenv("BRIDGE32_X87_POINTERS", v, 1); else unsetenv("BRIDGE32_X87_POINTERS");
#endif
}
static void pointers(void)
{
    static const uint8_t prog[] = {
        0xD9, 0x05, 0x00, 0x00, 0x50, 0x00,     /* fld dword [0x500000] */
        0xD9, 0x35, 0x40, 0x00, 0x50, 0x00,     /* fnstenv [0x500040]: masks everything */
        0xD9, 0x2D, 0x20, 0x00, 0x50, 0x00,     /* fldcw [0x500020]: invalid unmasked */
        0xD8, 0x05, 0x04, 0x00, 0x50, 0x00,     /* fadd dword [0x500004] */
        0xD9, 0x35, 0x60, 0x00, 0x50, 0x00,     /* fnstenv [0x500060] */
        0xCC
    };
    static const uint16_t cw = 0x037E;
    int mode, pass;
    for (mode = 0; mode < 2; mode++) {
        pointers_env(mode ? "fault" : NULL);
        for (pass = 0; pass < 2; pass++) {
            env e; b32_exit_info i; b32_exit r;
            uint32_t a[3], b[3];
            if (!env_init(&e)) { CHECK(0); break; }
            b32_cpu_set_jit(e.c, pass);
            b32_mem_write(e.m, 0x500020, &cw, 2);
            r = RUN(&e, prog, &i);
            CHECK_EQ(r, B32_EXIT_INT);
            b32_mem_read(e.m, 0x500040 + 12, a, 12);
            b32_mem_read(e.m, 0x500060 + 12, b, 12);
            CHECK_EQ(a[0], PROG_ORG);
            CHECK_EQ(a[1] >> 16, mode ? 0u : 0x105u);
            CHECK_EQ(a[2], mode ? 0u : 0x500000u);
            CHECK_EQ(b[0], PROG_ORG + 18);
            CHECK_EQ(b[1] >> 16, 0x005u);
            CHECK_EQ(b[2], 0x500004u);
            env_free(&e);
        }
    }
    pointers_env(NULL);
}

B32T_SUITE(b32t_fpu) = {
    { "fpu.arith", arith },
    { "fpu.save_restore", save_restore },
    { "fpu.deferred_fault", deferred_fault },
    { "fpu.stack_overflow", stack_overflow },
    { "fpu.pointers", pointers },
    { "simd.basic", simd_basic },
    { "simd.fault", simd_fault },
    { "simd.fp_models", fp_models },
    B32T_END
};
