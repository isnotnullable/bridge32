/*
 * x87 unit: arithmetic through memory, environment save and restore,
 * deferred exceptions and stack faults. The instruction-level checks
 * against real CPUs are in tests/insn.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "env.h"
#include "progs.h"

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

B32T_SUITE(b32t_fpu) = {
    { "fpu.arith", arith },
    { "fpu.save_restore", save_restore },
    { "fpu.deferred_fault", deferred_fault },
    { "fpu.stack_overflow", stack_overflow },
    B32T_END
};
