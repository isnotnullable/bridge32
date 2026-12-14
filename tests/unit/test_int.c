/*
 * Integer programs: whole instruction sequences the single-instruction
 * vectors can't express (loops, recursion, long rep runs, segments).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "env.h"

/* An int3 at the end of a program shows up as an INT 3 exit. */
static int at_int3(const b32_exit_info *i, b32_exit r)
{
    return r == B32_EXIT_INT && i->vector == 3;
}

static void sum_loop(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_sum_loop, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, EAX), 5050);
    CHECK_EQ(REG(&e, ECX), 0);
    CHECK_EQ(i.eip, PROG_ORG + sizeof prog_sum_loop);
    env_free(&e);
}

static void fib(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_fib, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, EAX), 832040);
    env_free(&e);
}

static void fact(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_fact, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, EAX), 3628800);
    CHECK_EQ(REG(&e, ESP), ENV_ESP);       /* ret 4 popped the argument */
    env_free(&e);
}

static void strings(void)
{
    env e; b32_exit_info i; b32_exit r;
    uint8_t src[4096], buf[5000];
    unsigned k;
    CHECK(env_init(&e));
    for (k = 0; k < sizeof src; k++) src[k] = (uint8_t)(k * 7 + 3);
    b32_mem_write(e.m, 0x500000, src, sizeof src);
    b32_mem_write(e.m, 0x700000, "Q", 1);
    r = RUN(&e, prog_strings, &i);
    CHECK(at_int3(&i, r));

    b32_mem_read(e.m, 0x600000, buf, 4000);
    CHECK(memcmp(buf, src, 4000) == 0);
    b32_mem_read(e.m, 0x700000, buf, 100);
    for (k = 0; k < 100; k++) CHECK_EQ(buf[k], 'Q');
    b32_mem_read(e.m, 0x610000, buf, 256);
    CHECK(memcmp(buf, src, 256) == 0);
    b32_mem_read(e.m, 0x620000, buf, 5000);
    for (k = 0; k < 5000; k++) if (buf[k] != 0x5A) break;
    CHECK_EQ(k, 5000);
    CHECK_EQ(env_rd32(&e, 0x630000 + 99 * 4), 0x11223344);
    CHECK_EQ(env_rd32(&e, 0x630000 + 100 * 4), 0);
    CHECK_EQ(REG(&e, ECX), 0);
    CHECK((b32_cpu_get_eflags(e.c) & B32_FLAG_ZF) != 0);
    CHECK_EQ(REG(&e, EDI), 0x620000 + 5000);
    env_free(&e);
}

static void fs_segment(void)
{
    env e; b32_exit_info i; b32_exit r;
    uint32_t teb[4] = { 0xAAAA0000u, 0xBBBB1111u, 0, 0x7000 };
    CHECK(env_init(&e));
    b32_mem_map(e.m, 0x7000, 0x1000, B32_PROT_RW);
    teb[3] = 0; /* fs:0x0C */
    b32_mem_write(e.m, 0x7000, teb, sizeof teb);
    {
        uint32_t self = 0x7000;
        b32_mem_write(e.m, 0x7018, &self, 4);
    }
    env_load(&e, prog_fs_seg, sizeof prog_fs_seg);
    b32_cpu_set_seg_base(e.c, B32_FS, 0x7000);
    r = b32_cpu_run(e.c, 1000, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, EAX), 0x7000);
    CHECK_EQ(REG(&e, EBX), 0xAAAA0000u);
    CHECK_EQ(REG(&e, ECX), 0xBBBB1111u);
    CHECK_EQ(env_rd32(&e, 0x7008), 0xCAFEBABEu);
    env_free(&e);
}

static void addr16(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    b32_mem_map(e.m, 0x1000, 0x10000, B32_PROT_RW);
    {
        uint32_t v = 0x12345678, w = 0x9ABCDEF0;
        b32_mem_write(e.m, 0x2340, &v, 4);
        b32_mem_write(e.m, 0x3000 + 0x40 - 2, &w, 4);
    }
    env_load(&e, prog_addr16, sizeof prog_addr16);
    /* the upper halves must be ignored by 16-bit addressing */
    b32_cpu_set_reg(e.c, B32_EBX, 0xFFFF2340u);
    b32_cpu_set_reg(e.c, B32_ESI, 0x00010003u);
    b32_cpu_set_reg(e.c, B32_EBP, 0x00053000u);
    b32_cpu_set_reg(e.c, B32_EDI, 0x00000040u);
    r = b32_cpu_run(e.c, 1000, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, EAX), 0x12345678);
    CHECK_EQ(REG(&e, EDX), 0x2348);
    CHECK_EQ(REG(&e, ECX), 0x9ABCDEF0u);
    env_free(&e);
}

static void bt_far(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_bt_far, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(env_rd32(&e, 0x500100 - 16), 1u << 28);
    CHECK_EQ(REG(&e, ECX) & 0xFFFF, 0x0100);      /* cl = 0 (was clear), ch = 1 */
    CHECK_EQ(env_rd32(&e, 0x500100 + 124), 1u << 8);
    env_free(&e);
}

static void misc(void)
{
    env e; b32_exit_info i; b32_exit r;
    char vendor[13] = { 0 };
    CHECK(env_init(&e));
    r = RUN(&e, prog_misc, &i);
    CHECK(at_int3(&i, r));
    CHECK_EQ(REG(&e, ESI), ENV_ESP);                 /* push esp pushed the old value */
    b32_mem_read(e.m, 0x500000, vendor, 12);
    CHECK(strcmp(vendor, "GenuineIntel") == 0);
    CHECK((REG(&e, EBP) & (1u << 8)) != 0);           /* CX8 */
    CHECK((REG(&e, EBP) & (1u << 15)) != 0);          /* CMOV */
    CHECK((REG(&e, EAX) & 0x200000u) != 0);           /* ID flag toggles */
    CHECK((REG(&e, EAX) & 0x202u) == 0x202u);         /* IF and bit 1 */
    CHECK_EQ(REG(&e, ESP), ENV_ESP);
    env_free(&e);
}

B32T_SUITE(b32t_int) = {
    { "int.sum_loop", sum_loop },
    { "int.fib", fib },
    { "int.fact_recursive", fact },
    { "int.strings", strings },
    { "int.fs_segment", fs_segment },
    { "int.addr16", addr16 },
    { "int.bt_far_offsets", bt_far },
    { "int.misc", misc },
    B32T_END
};
