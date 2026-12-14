/*
 * Run loop behaviour: exits, faults, restarts, the translation cache.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "env.h"

static void divide_error(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_div0, &i);
    CHECK_EQ(r, B32_EXIT_DE);
    CHECK_EQ(i.eip, PROG_ORG + 9);                    /* at the div */
    CHECK_EQ(b32_cpu_get_eip(e.c), PROG_ORG + 9);
    CHECK_EQ(REG(&e, EAX), 1234);                     /* untouched */
    CHECK_EQ(i.executed, 3);
    env_free(&e);
}

static void page_fault_restart(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_pf_write, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.fault_addr, 0x900000);
    CHECK_EQ(i.write, 1);
    CHECK_EQ(i.exec, 0);
    CHECK_EQ(i.eip, PROG_ORG + 5);
    /* map the page and resume at the same instruction */
    CHECK_EQ(b32_mem_map(e.m, 0x900000, 0x1000, B32_PROT_RW), B32_OK);
    r = b32_cpu_run(e.c, 100, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EBX), 0x55);
    env_free(&e);
}

static void read_only_write(void)
{
    static const uint8_t code[] = { 0x89, 0x05, 0x00, 0x00, 0x50, 0x00, 0xCC }; /* mov [0x500000], eax */
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    b32_mem_protect(e.m, 0x500000, 0x1000, B32_PROT_READ);
    r = RUN(&e, code, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.write, 1);
    env_free(&e);
}

static void cross_page_access(void)
{
    /* mov eax, [0x50FFFE]: two bytes in the last mapped page, two beyond */
    static const uint8_t code[] = { 0xA1, 0xFE, 0xFF, 0x50, 0x00, 0xCC };
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, code, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.fault_addr, 0x510000);
    CHECK_EQ(i.write, 0);
    CHECK_EQ(b32_mem_map(e.m, 0x510000, 0x1000, B32_PROT_RW), B32_OK);
    {
        uint32_t v = 0xDDCCBBAA;
        b32_mem_write(e.m, 0x50FFFE, &v, 4);
    }
    r = b32_cpu_run(e.c, 100, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EAX), 0xDDCCBBAAu);
    env_free(&e);
}

static void exec_fault(void)
{
    static const uint8_t code[] = { 0xE9, 0xFB, 0xEF, 0x0F, 0x00 };  /* jmp 0x500000 */
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, code, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.exec, 1);
    CHECK_EQ(i.fault_addr, 0x500000);
    CHECK_EQ(b32_cpu_get_eip(e.c), 0x500000);
    env_free(&e);
}

static void block_ends_at_unmapped_page(void)
{
    /* nops up to the end of the code mapping: they run, then the fetch of
     * the next page faults with eip there */
    env e; b32_exit_info i; b32_exit r;
    uint8_t nops[16];
    CHECK(env_init(&e));
    memset(nops, 0x90, sizeof nops);
    b32_mem_write(e.m, PROG_ORG + 0x2000 - 16, nops, 16);
    b32_cpu_reset(e.c);
    b32_cpu_set_eip(e.c, PROG_ORG + 0x2000 - 16);
    r = b32_cpu_run(e.c, 1000, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.exec, 1);
    CHECK_EQ(i.fault_addr, PROG_ORG + 0x2000);
    CHECK_EQ(i.executed, 16);
    env_free(&e);
}

static void self_modifying_code(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_smc, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EBX), 7);
    CHECK_EQ(REG(&e, EAX), 42);
    env_free(&e);
}

static void host_write_invalidates(void)
{
    env e; b32_exit_info i; b32_exit r;
    static const uint8_t a[] = { 0xB8, 0x01, 0, 0, 0, 0xCC };    /* mov eax, 1 */
    static const uint8_t b[] = { 0xB8, 0x02, 0, 0, 0, 0xCC };    /* mov eax, 2 */
    CHECK(env_init(&e));
    r = RUN(&e, a, &i);
    CHECK_EQ(REG(&e, EAX), 1);
    r = RUN(&e, b, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EAX), 2);
    env_free(&e);
}

static void budget_and_cache(void)
{
    env e; b32_exit_info i; b32_exit r;
    b32_cpu_stats st;
    CHECK(env_init(&e));
    r = RUN(&e, prog_budget, &i);
    (void)r;
    env_load(&e, prog_budget, sizeof prog_budget);
    r = b32_cpu_run(e.c, 5000, &i);
    CHECK_EQ(r, B32_EXIT_BUDGET);
    CHECK(i.executed >= 5000 && i.executed < 5100);
    CHECK_EQ(b32_cpu_get_eip(e.c), PROG_ORG);
    b32_cpu_get_stats(e.c, &st);
    CHECK(st.blocks_built <= 2);
    env_free(&e);
}

static void sentinel_call(void)
{
    /* Host-to-guest call by hand: push args and a sentinel return address. */
    env e; b32_exit_info i; b32_exit r;
    uint32_t frame[3] = { 0xFFFF0000u, 40, 2 };
    CHECK(env_init(&e));
    env_load(&e, prog_func5, sizeof prog_func5);
    b32_mem_write(e.m, ENV_ESP - 12, frame, sizeof frame);
    b32_cpu_set_reg(e.c, B32_ESP, ENV_ESP - 12);
    b32_cpu_set_sentinel(e.c, 0xFFFF0000u);
    r = b32_cpu_run(e.c, 1000, &i);
    CHECK_EQ(r, B32_EXIT_SENTINEL);
    CHECK_EQ(REG(&e, EAX), 42);
    CHECK_EQ(REG(&e, ESP), ENV_ESP - 8);
    env_free(&e);
}

static void int_and_ud(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_intn, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(i.vector, 0x80);
    CHECK_EQ(i.eip, PROG_ORG + 7);
    CHECK_EQ(REG(&e, EAX), 1);
    r = b32_cpu_run(e.c, 100, &i);                  /* resume after int */
    CHECK_EQ(r, B32_EXIT_UD);
    CHECK_EQ(i.eip, PROG_ORG + 12);
    CHECK_EQ(REG(&e, EAX), 2);
    env_free(&e);
}

static void x87_not_yet(void)
{
    env e; b32_exit_info i; b32_exit r;
    CHECK(env_init(&e));
    r = RUN(&e, prog_x87, &i);
    CHECK_EQ(r, B32_EXIT_UD);
    CHECK_EQ(i.eip, PROG_ORG + 1);
    env_free(&e);
}

static void step_mode(void)
{
    env e; b32_exit_info i; b32_exit r;
    int n = 0;
    CHECK(env_init(&e));
    env_load(&e, prog_sum_loop, sizeof prog_sum_loop);
    for (;;) {
        r = b32_cpu_step(e.c, &i);
        n++;
        if (r != B32_EXIT_BUDGET || n > 1000) break;
    }
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, EAX), 5050);
    CHECK_EQ(n, 2 + 200 + 1);
    env_free(&e);
}

B32T_SUITE(b32t_cpu) = {
    { "cpu.divide_error", divide_error },
    { "cpu.page_fault_restart", page_fault_restart },
    { "cpu.read_only_write", read_only_write },
    { "cpu.cross_page_access", cross_page_access },
    { "cpu.exec_fault", exec_fault },
    { "cpu.block_ends_at_unmapped_page", block_ends_at_unmapped_page },
    { "cpu.self_modifying_code", self_modifying_code },
    { "cpu.host_write_invalidates", host_write_invalidates },
    { "cpu.budget_and_cache", budget_and_cache },
    { "cpu.sentinel_call", sentinel_call },
    { "cpu.int_and_ud", int_and_ud },
    { "cpu.x87_not_yet", x87_not_yet },
    { "cpu.step_mode", step_mode },
    B32T_END
};
