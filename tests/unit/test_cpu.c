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

/* A fault in the middle of a run of pushes: esp and the stack are as the
 * pushes before it left them, and the run goes on from there. */
static void push_run_fault(void)
{
    static const uint8_t code[] = {
        0xBC, 0x08, 0x10, 0x90, 0x00,       /* mov esp, 0x901008 */
        0xB8, 0x01, 0x00, 0x00, 0x00, 0xBB, 0x02, 0x00, 0x00, 0x00,   /* mov eax, 1; mov ebx, 2 */
        0xB9, 0x03, 0x00, 0x00, 0x00, 0xBA, 0x04, 0x00, 0x00, 0x00,   /* mov ecx, 3; mov edx, 4 */
        0x50, 0x53, 0x51, 0x52,             /* push eax, ebx, ecx (the page below), edx */
        0x5E, 0x5F, 0x5D, 0xCC              /* pop esi, edi, ebp; int3 */
    };
    env e; b32_exit_info i; b32_exit r;
    uint32_t v[2] = { 0, 0 };
    CHECK(env_init(&e));
    CHECK_EQ(b32_mem_map(e.m, 0x901000, 0x1000, B32_PROT_RW), B32_OK);
    r = RUN(&e, code, &i);
    CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
    CHECK_EQ(i.fault_addr, 0x900FFC);
    CHECK_EQ(i.write, 1);
    CHECK_EQ(i.eip, PROG_ORG + 27);
    CHECK_EQ(REG(&e, ESP), 0x901000);
    CHECK_EQ(b32_mem_read(e.m, 0x901000, v, 8), B32_OK);
    CHECK_EQ(v[0], 2);
    CHECK_EQ(v[1], 1);
    CHECK_EQ(b32_mem_map(e.m, 0x900000, 0x1000, B32_PROT_RW), B32_OK);
    r = b32_cpu_run(e.c, 100, &i);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(REG(&e, ESP), 0x901004);
    CHECK_EQ(REG(&e, ESI), 4);
    CHECK_EQ(REG(&e, EDI), 3);
    CHECK_EQ(REG(&e, EBP), 2);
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

/* Jumps through tables of code addresses, which the JIT takes through a
 * shadow of the table when the table's page is read-only: jmp [t + i*4]
 * with a table that runs over a page boundary, mov r, [t + i*4] and jmp r
 * with a writable and with a read-only table, and jmp [slot]. The tables
 * change between runs, by a host write and by a change of protection. JIT
 * and interpreter must agree with the model below, in one run and in
 * slices. */
#define JT_RO 0x800000u
#define JT_T1 (JT_RO + 0xFF0u)      /* entries 4..7 are on the next page */
#define JT_T3 (JT_RO + 0x1100u)
#define JT_T4 (JT_RO + 0x1200u)
#define JT_T2 0x500000u

static void jt_put32(uint8_t *p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static void jt_rel(uint8_t *code, uint32_t at, uint32_t to) { jt_put32(code + at, to - (at + 4)); }

static size_t jt_program(uint8_t *code, uint32_t n)
{
    static const uint8_t head[] = { 0x89, 0xC8, 0x83, 0xE0, 0x07 };       /* mov eax, ecx; and eax, 7 */
    uint32_t k;
    memset(code, 0xCC, 0x400);
    code[0] = 0x31; code[1] = 0xDB;                                       /* xor ebx, ebx */
    code[2] = 0xB9; jt_put32(code + 3, n);                                /* mov ecx, n */
    memcpy(code + 0x07, head, 5);                                         /* loop: */
    code[0x0C] = 0x83; code[0x0D] = 0xF8; code[0x0E] = 0x03;              /* cmp eax, 3 */
    code[0x0F] = 0xFF; code[0x10] = 0x24; code[0x11] = 0x85; jt_put32(code + 0x12, JT_T1);   /* jmp [T1 + eax*4] */
    memcpy(code + 0x20, head, 5);
    code[0x25] = 0x8B; code[0x26] = 0x14; code[0x27] = 0x85; jt_put32(code + 0x28, JT_T2);   /* mov edx, [T2 + eax*4] */
    code[0x2C] = 0xFF; code[0x2D] = 0xE2;                                 /* jmp edx */
    memcpy(code + 0x40, head, 5);
    code[0x45] = 0x8B; code[0x46] = 0x14; code[0x47] = 0x85; jt_put32(code + 0x48, JT_T3);
    code[0x4C] = 0xFF; code[0x4D] = 0xE2;
    code[0x60] = 0xFF; code[0x61] = 0x25; jt_put32(code + 0x62, JT_T4);   /* jmp [T4] */
    code[0x70] = 0x49;                                                    /* dec ecx */
    code[0x71] = 0x0F; code[0x72] = 0x85; jt_rel(code, 0x73, 0x07);       /* jnz loop */
    code[0x77] = 0xCC;
    code[0x80] = 0x43;                                                    /* the other target of [T4]: inc ebx */
    code[0x81] = 0xE9; jt_rel(code, 0x82, 0x70);
    for (k = 0; k < 8; k++) {
        uint8_t *a = code + 0x100 + 16 * k, *b = code + 0x200 + 16 * k, *c = code + 0x300 + 16 * k;
        a[0] = 0x8D; a[1] = 0x5C; a[2] = 0x5B; a[3] = (uint8_t)(k + 1);   /* lea ebx, [ebx + ebx*2 + k + 1] */
        a[4] = 0x83; a[5] = 0xD3; a[6] = 0x00;                            /* adc ebx, 0: the cmp's carry */
        a[7] = 0xE9; jt_rel(code, 0x100 + 16 * k + 8, 0x20);
        b[0] = 0x8D; b[1] = 0x5C; b[2] = 0x9B; b[3] = (uint8_t)k;         /* lea ebx, [ebx + ebx*4 + k] */
        b[4] = 0xE9; jt_rel(code, 0x200 + 16 * k + 5, 0x40);
        c[0] = 0x8D; c[1] = 0x5C; c[2] = 0x1B; c[3] = (uint8_t)(k + 3);   /* lea ebx, [ebx + ebx + k + 3] */
        c[4] = 0xE9; jt_rel(code, 0x300 + 16 * k + 5, 0x60);
    }
    return 0x400;
}

static void jt_tables(env *e, const uint8_t *p1, const uint8_t *p2, const uint8_t *p3, int alt, int reprotect)
{
    uint8_t t[32];
    uint32_t k;
    if (reprotect) CHECK_EQ(b32_mem_protect(e->m, JT_RO, 0x2000, B32_PROT_RW), B32_OK);
    for (k = 0; k < 8; k++) jt_put32(t + 4 * k, PROG_ORG + 0x100 + 16 * p1[k]);
    b32_mem_write(e->m, JT_T1, t, 32);
    for (k = 0; k < 8; k++) jt_put32(t + 4 * k, PROG_ORG + 0x200 + 16 * p2[k]);
    b32_mem_write(e->m, JT_T2, t, 32);
    for (k = 0; k < 8; k++) jt_put32(t + 4 * k, PROG_ORG + 0x300 + 16 * p3[k]);
    b32_mem_write(e->m, JT_T3, t, 32);
    jt_put32(t, PROG_ORG + (alt ? 0x80 : 0x70));
    b32_mem_write(e->m, JT_T4, t, 4);
    if (reprotect) CHECK_EQ(b32_mem_protect(e->m, JT_RO, 0x2000, B32_PROT_READ), B32_OK);
}

static uint32_t jt_model(uint32_t n, const uint8_t *p1, const uint8_t *p2, const uint8_t *p3, int alt)
{
    uint32_t ebx = 0, ecx;
    for (ecx = n; ecx; ecx--) {
        uint32_t i = ecx & 7;
        ebx = ebx * 3 + p1[i] + 1u + (i < 3);
        ebx = ebx * 5 + p2[i];
        ebx = ebx * 2 + p3[i] + 3u;
        if (alt) ebx++;
    }
    return ebx;
}

static void jump_tables(void)
{
    static const uint8_t perm[3][8] = { { 0, 1, 2, 3, 4, 5, 6, 7 }, { 5, 2, 7, 0, 3, 6, 1, 4 }, { 7, 7, 1, 0, 2, 2, 6, 3 } };
    static const uint8_t far[] = { 0xB8, 0x00, 0x00, 0x10, 0x00,                 /* mov eax, 0x100000 */
                                   0xFF, 0x24, 0x85, 0x00, 0x10, 0x80, 0x00,     /* jmp [0x801000 + eax*4] */
                                   0xCC };
    uint8_t code[0x400];
    const uint32_t n = 3000;
    uint64_t count[2] = { 0, 0 };
    int pass, round;
    for (pass = 0; pass < 2; pass++) {
        env e; b32_exit_info i; b32_exit r;
        if (!env_init(&e)) { CHECK(0); return; }
        CHECK_EQ(b32_mem_map(e.m, JT_RO, 0x2000, B32_PROT_RW), B32_OK);
        CHECK_EQ(b32_mem_protect(e.m, JT_RO, 0x2000, B32_PROT_READ), B32_OK);
        b32_cpu_set_jit(e.c, pass);
        jt_program(code, n);
        env_load(&e, code, sizeof code);
        for (round = 0; round < 6; round++) {
            const uint8_t *p1 = perm[round % 3], *p2 = perm[(round + 1) % 3], *p3 = perm[(round + 2) % 3];
            int alt = round & 1;
            /* the tables change under translated code: by a host write
             * alone, and with the protection lifted meanwhile */
            jt_tables(&e, p1, p2, p3, alt, round >= 3);
            b32_cpu_set_reg(e.c, B32_ESP, ENV_ESP);
            b32_cpu_set_eip(e.c, PROG_ORG);
            if (round == 2 || round == 5) {
                /* in slices, so that the poll falls on the jumps too */
                int guard = 0;
                do r = b32_cpu_run(e.c, 77 + (uint64_t)round, &i); while (r == B32_EXIT_BUDGET && ++guard < 100000);
            } else {
                r = b32_cpu_run(e.c, 0, &i);
                if (round == 0) count[pass] = i.executed;
            }
            CHECK_EQ(r, B32_EXIT_INT);
            CHECK_EQ(REG(&e, EBX), jt_model(n, p1, p2, p3, alt));
        }
        /* an index that leaves the table for an unmapped page: the guest's fault */
        r = RUN(&e, far, &i);
        CHECK_EQ(r, B32_EXIT_PAGE_FAULT);
        CHECK_EQ(i.fault_addr, 0x801000u + 0x400000u);
        CHECK_EQ(i.eip, PROG_ORG + 5);
        CHECK_EQ(i.executed, 1);
        env_free(&e);
    }
    CHECK_EQ(count[0], count[1]);
}

/* Runs a program in slices of 1 to 40 instructions: after every slice the
 * state must be the one the interpreter has after the same number of
 * single steps. Returns what the program left at 0x500004. */
static uint32_t run_slices(const uint8_t *code, size_t n_code)
{
    env e[2]; b32_exit_info i; b32_exit r = B32_EXIT_BUDGET;
    uint64_t total = 0, full;
    int k, bad = 0, slices = 0;
    uint32_t out;
    unsigned q;
    if (!env_init(&e[0])) { CHECK(0); return 0; }
    if (!env_init(&e[1])) { CHECK(0); env_free(&e[0]); return 0; }
    b32_cpu_set_jit(e[1].c, 0);
    /* once through, so that the slices run translated code */
    for (k = 0; k < 2; k++) {
        r = env_run(&e[k], code, n_code, &i);
        CHECK_EQ(r, B32_EXIT_INT);
        b32_cpu_set_reg(e[k].c, B32_ESP, ENV_ESP);
        b32_cpu_set_eip(e[k].c, PROG_ORG);
    }
    full = i.executed;
    r = B32_EXIT_BUDGET;
    for (q = 0; r != B32_EXIT_INT && slices < 100000; q++, slices++) {
        uint8_t fx[2][512];
        b32_exit_info s;
        uint64_t n;
        int reg;
        r = b32_cpu_run(e[0].c, 1 + q % 40, &i);
        if (r != B32_EXIT_BUDGET && r != B32_EXIT_INT) { bad++; break; }
        total += i.executed;
        for (n = 0; n < i.executed; n++) b32_cpu_step(e[1].c, &s);
        if (b32_cpu_get_eip(e[0].c) != b32_cpu_get_eip(e[1].c)) bad++;
        if ((b32_cpu_get_eflags(e[0].c) ^ b32_cpu_get_eflags(e[1].c)) & 0x8D5u) bad++;
        for (reg = 0; reg < 8; reg++)
            if (b32_cpu_get_reg(e[0].c, (b32_reg)reg) != b32_cpu_get_reg(e[1].c, (b32_reg)reg)) bad++;
        b32_cpu_get_fxstate(e[0].c, fx[0]);
        b32_cpu_get_fxstate(e[1].c, fx[1]);
        if (memcmp(fx[0], fx[1], 512)) bad++;
        if (bad) break;
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(r, B32_EXIT_INT);
    CHECK_EQ(total, full);
    CHECK_EQ(REG(&e[0], EBX), REG(&e[1], EBX));
    CHECK_EQ(env_rd32(&e[0], 0x500004), env_rd32(&e[1], 0x500004));
    out = env_rd32(&e[0], 0x500004);
    env_free(&e[0]);
    env_free(&e[1]);
    return out;
}

/* Loops in slices: translated code tests for the poll ahead of a loop's
 * compare and jump back, so a stop there leaves those two for later. The
 * loops end in dec + jnz (with a carry that goes around), cmp with memory
 * + jb, x87 instructions before dec + jnz, fcomi + jb, cmp of registers +
 * jb (whose carry the loop's top adds), sub + jnz, and a jnz on flags
 * that a test two instructions back set. After every
 * slice, of every length from 1 to 40, the state must be the one the
 * interpreter has after the same number of single steps. */
static void loop_slices(void)
{
    enum { N = 300 };
    static const uint8_t code[] = {
        0xBE, 0x00, 0x00, 0x50, 0x00,               /* 00 mov esi, 0x500000      */
        0xC7, 0x06, N & 0xFF, N >> 8, 0, 0,         /* 05 mov dword [esi], N     */
        0xB9, N & 0xFF, N >> 8, 0, 0,               /* 0B mov ecx, N             */
        0x31, 0xDB,                                 /* 10 xor ebx, ebx           */
        0xF9,                                       /* 12 stc                    */
        0x83, 0xD3, 0x03,                           /* 13 adc ebx, 3             */
        0x49,                                       /* 16 dec ecx                */
        0x75, 0xFA,                                 /* 17 jnz 13                 */
        0x31, 0xC0,                                 /* 19 xor eax, eax           */
        0x8D, 0x5C, 0x5B, 0x01,                     /* 1B lea ebx, [ebx+ebx*2+1] */
        0x40,                                       /* 1F inc eax                */
        0x3B, 0x06,                                 /* 20 cmp eax, [esi]         */
        0x72, 0xF7,                                 /* 22 jb 1B                  */
        0xB9, N & 0xFF, N >> 8, 0, 0,               /* 24 mov ecx, N             */
        0xD9, 0xE8,                                 /* 29 fld1                   */
        0xD9, 0xEE,                                 /* 2B fldz                   */
        0xD8, 0xC1,                                 /* 2D fadd st, st(1)         */
        0xEB, 0x00,                                 /* 2F jmp 31: a new block    */
        0xD9, 0xC9,                                 /* 31 fxch st(1)             */
        0xD9, 0xC9,                                 /* 33 fxch st(1)             */
        0x49,                                       /* 35 dec ecx                */
        0x75, 0xF5,                                 /* 36 jnz 2D                 */
        0xDB, 0x06,                                 /* 38 fild dword [esi]       */
        0xD9, 0xEE,                                 /* 3A fldz                   */
        0xD8, 0xC3,                                 /* 3C fadd st, st(3)         */
        0xDB, 0xF1,                                 /* 3E fcomi st, st(1)        */
        0x72, 0xFA,                                 /* 40 jb 3C                  */
        0xD9, 0x5E, 0x04,                           /* 42 fstp dword [esi+4]     */
        0xDD, 0xD8,                                 /* 45 fstp st(0)             */
        0xD9, 0x5E, 0x08,                           /* 47 fstp dword [esi+8]     */
        0xDD, 0xD8,                                 /* 4A fstp st(0)             */
        0xBA, N & 0xFF, N >> 8, 0, 0,               /* 4C mov edx, N             */
        0x31, 0xC0,                                 /* 51 xor eax, eax           */
        0x11, 0xDB,                                 /* 53 adc ebx, ebx: the cmp's carry, around the loop */
        0x40,                                       /* 55 inc eax                */
        0x39, 0xD0,                                 /* 56 cmp eax, edx           */
        0x72, 0xF9,                                 /* 58 jb 53                  */
        0xB9, N & 0xFF, N >> 8, 0, 0,               /* 5A mov ecx, N             */
        0x8D, 0x5C, 0x4B, 0x01,                     /* 5F lea ebx, [ebx+ecx*2+1] */
        0x83, 0xE9, 0x01,                           /* 63 sub ecx, 1             */
        0x75, 0xF7,                                 /* 66 jnz 5F                 */
        0xB9, N & 0xFF, N >> 8, 0, 0,               /* 68 mov ecx, N             */
        0xD1, 0xD3,                                 /* 6D rcl ebx, 1             */
        0x83, 0xC0, 0x03,                           /* 6F add eax, 3             */
        0x85, 0xC1,                                 /* 72 test ecx, eax          */
        0x8D, 0x49, 0xFF,                           /* 74 lea ecx, [ecx-1]       */
        0x75, 0xF4,                                 /* 77 jnz 6D                 */
        0x89, 0x5E, 0x0C,                           /* 79 mov [esi+12], ebx      */
        0xCC
    };
    CHECK_EQ(run_slices(code, sizeof code), 0x43960000u);   /* 300.0f */
}

/* Translated code goes on from a block into the blocks it leads to, as
 * one unit: a loop with an if and else, x87 instructions on some of its
 * paths only (the unit then has the loop twice, once knowing that the x87
 * state is loaded), a block that is jumped to from outside the loop later,
 * and a jcc whose way on is back to code the unit has already. In one run
 * and in slices, against the interpreter's single steps. */
static void units(void)
{
    static const uint8_t code[] = {
        0xBE, 0x00, 0x00, 0x50, 0x00,               /* 00 mov esi, 0x500000      */
        0xB9, 0x2C, 0x01, 0x00, 0x00,               /* 05 mov ecx, 300           */
        0x31, 0xDB,                                 /* 0A xor ebx, ebx           */
        0x31, 0xFF,                                 /* 0C xor edi, edi           */
        0xD9, 0xEE,                                 /* 0E fldz                   */
        0xF6, 0xC1, 0x01,                           /* 10 L: test cl, 1          */
        0x74, 0x08,                                 /* 13 jz E                   */
        0xD9, 0xE8,                                 /* 15 fld1                   */
        0xDE, 0xC1,                                 /* 17 faddp st(1), st        */
        0x01, 0xCB,                                 /* 19 add ebx, ecx           */
        0xEB, 0x0F,                                 /* 1B jmp J                  */
        0x9C,                                       /* 1D E: pushfd              */
        0x9D,                                       /* 1E popfd: by its handler, which takes the x87 state back */
        0x8D, 0x1C, 0x5B,                           /* 1F lea ebx, [ebx+ebx*2]   */
        0xF6, 0xC1, 0x02,                           /* 22 test cl, 2             */
        0x75, 0x05,                                 /* 25 jnz J                  */
        0xD8, 0xC0,                                 /* 27 fadd st, st(0)         */
        0xD8, 0x66, 0x08,                           /* 29 fsub dword [esi+8]     */
        0x81, 0xFB, 0x00, 0x00, 0x01, 0x00,         /* 2C J: cmp ebx, 0x10000    */
        0x72, 0x06,                                 /* 32 jb K                   */
        0x81, 0xE3, 0xFF, 0xFF, 0x00, 0x00,         /* 34 and ebx, 0xFFFF        */
        0x49,                                       /* 3A K: dec ecx             */
        0x75, 0xD3,                                 /* 3B jnz L                  */
        0x85, 0xFF,                                 /* 3D test edi, edi          */
        0x75, 0x08,                                 /* 3F jnz D                  */
        0x47,                                       /* 41 inc edi                */
        0xB9, 0x07, 0x00, 0x00, 0x00,               /* 42 mov ecx, 7             */
        0xEB, 0xF1,                                 /* 47 jmp K                  */
        0xD9, 0x5E, 0x04,                           /* 49 D: fstp dword [esi+4]  */
        0x89, 0x1E,                                 /* 4C mov [esi], ebx         */
        0xCC
    };
    CHECK_EQ(run_slices(code, sizeof code), 0x66000000u);   /* 2^77, to single precision */
}

B32T_SUITE(b32t_cpu) = {
    { "cpu.divide_error", divide_error },
    { "cpu.page_fault_restart", page_fault_restart },
    { "cpu.push_run_fault", push_run_fault },
    { "cpu.read_only_write", read_only_write },
    { "cpu.cross_page_access", cross_page_access },
    { "cpu.exec_fault", exec_fault },
    { "cpu.block_ends_at_unmapped_page", block_ends_at_unmapped_page },
    { "cpu.self_modifying_code", self_modifying_code },
    { "cpu.host_write_invalidates", host_write_invalidates },
    { "cpu.budget_and_cache", budget_and_cache },
    { "cpu.loop_slices", loop_slices },
    { "cpu.units", units },
    { "cpu.sentinel_call", sentinel_call },
    { "cpu.int_and_ud", int_and_ud },
    { "cpu.step_mode", step_mode },
    { "cpu.jump_tables", jump_tables },
    B32T_END
};
