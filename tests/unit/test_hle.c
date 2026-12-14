/*
 * HLE traps: host functions called from guest code, their arguments and
 * returns, exits they request, and guest calls nested inside them.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "env.h"

#define THUNKS 0x700000u   /* data page reused as code for the thunks */

static void add2(b32_cpu *c, void *user)
{
    (*(int *)user)++;
    b32_cpu_set_reg(c, B32_EAX, b32_hle_arg(c, 0) + b32_hle_arg(c, 1));
}

static void stopper(b32_cpu *c, void *user)
{
    (void)user;
    b32_cpu_set_reg(c, B32_EAX, 0x5150);
    b32_cpu_request_exit(c, B32_EXIT_HOST);
}

static uint32_t put_thunk(env *e, uint32_t at, int idx, uint16_t pop)
{
    uint8_t buf[B32_HLE_THUNK_SIZE];
    unsigned n = b32_hle_thunk(buf, idx, pop);
    b32_mem_write(e->m, at, buf, n);
    return n;
}

static void t_thunk_bytes(void)
{
    uint8_t b[B32_HLE_THUNK_SIZE];
    CHECK_EQ(b32_hle_thunk(b, 0x01020304, 0), 7);
    CHECK(b[0] == 0x0F && b[1] == 0x3F && b[2] == 4 && b[5] == 1 && b[6] == 0xC3);
    CHECK_EQ(b32_hle_thunk(b, 5, 12), 9);
    CHECK(b[6] == 0xC2 && b[7] == 12 && b[8] == 0);
}

static void t_cdecl_and_stdcall(void)
{
    env e;
    b32_exit_info info;
    int calls = 0, i1, i2;
    /* push 30; push 12; call cdecl; add esp,8; mov ebx,eax;
     * push 5; push 6; call stdcall; int3 */
    static const uint8_t prog[] = {
        0x6A, 30, 0x6A, 12, 0xB8, 0x00, 0x00, 0x70, 0x00, 0xFF, 0xD0, 0x83, 0xC4, 0x08, 0x89, 0xC3,
        0x6A, 5, 0x6A, 6, 0xB8, 0x10, 0x00, 0x70, 0x00, 0xFF, 0xD0, 0xCC
    };
    CHECK(env_init(&e));
    b32_mem_protect(e.m, THUNKS, 0x1000, B32_PROT_RWX);
    i1 = b32_cpu_add_hle(e.c, add2, &calls);
    i2 = b32_cpu_add_hle(e.c, add2, &calls);
    CHECK(i1 >= 0 && i2 == i1 + 1);
    put_thunk(&e, THUNKS, i1, 0);
    put_thunk(&e, THUNKS + 0x10, i2, 8);
    CHECK_EQ(RUN(&e, prog, &info), B32_EXIT_INT);
    CHECK_EQ(calls, 2);
    CHECK_EQ(REG(&e, EBX), 42);
    CHECK_EQ(REG(&e, EAX), 11);
    CHECK_EQ(REG(&e, ESP), ENV_ESP);     /* the stdcall thunk popped its 8 bytes */
    env_free(&e);
}

static void t_request_exit(void)
{
    env e;
    b32_exit_info info;
    int idx;
    /* call thunk; int3 */
    static const uint8_t prog[] = { 0xB8, 0x00, 0x00, 0x70, 0x00, 0xFF, 0xD0, 0xCC };
    CHECK(env_init(&e));
    b32_mem_protect(e.m, THUNKS, 0x1000, B32_PROT_RWX);
    idx = b32_cpu_add_hle(e.c, stopper, NULL);
    put_thunk(&e, THUNKS, idx, 0);
    CHECK_EQ(RUN(&e, prog, &info), B32_EXIT_HOST);
    CHECK_EQ(info.hle_index, idx);
    CHECK_EQ(REG(&e, EAX), 0x5150);
    /* stopped after the trap, before the ret; resuming finishes the call */
    CHECK_EQ(b32_cpu_get_eip(e.c), THUNKS + 6);
    CHECK_EQ(b32_cpu_run(e.c, 1000, &info), B32_EXIT_INT);
    CHECK_EQ(info.hle_index, -1);
    CHECK_EQ(REG(&e, ESP), ENV_ESP);
    env_free(&e);
}

static void t_bad_index(void)
{
    env e;
    b32_exit_info info;
    static const uint8_t prog[] = { 0x0F, 0x3F, 0x09, 0x00, 0x00, 0x00, 0xCC };
    CHECK(env_init(&e));
    CHECK_EQ(RUN(&e, prog, &info), B32_EXIT_UD);
    CHECK_EQ(info.eip, PROG_ORG);
    env_free(&e);
}

/* ---- nesting through the process API ------------------------------------- */

typedef struct { b32_process *p; uint32_t square; int depth, max_depth, flush; } nest_ctx;

/* cube(x) = x * square(x), where square runs in the guest */
static void cube(b32_cpu *c, void *user)
{
    nest_ctx *n = (nest_ctx *)user;
    uint32_t x = b32_hle_arg(c, 0), sq = 0, arg = x;
    b32_exit r;
    n->depth++;
    if (n->flush) b32_cpu_flush_code(c);
    if (n->depth > n->max_depth) n->max_depth = n->depth;
    r = b32_process_call(n->p, n->square, B32_CDECL, &arg, 1, &sq, NULL);
    n->depth--;
    b32_cpu_set_reg(c, B32_EAX, r == B32_EXIT_NONE ? x * sq : 0xDEAD);
}

static void t_nested_calls(void)
{
    b32_process *p = b32_process_create(NULL);
    b32_mem *m;
    nest_ctx n;
    uint32_t code = 0x20000000u, ret = 0, args[1];
    uint8_t thunk[B32_HLE_THUNK_SIZE];
    int idx;
    /* square: mov eax,[esp+4]; imul eax,eax; ret
     * outer:  push dword [esp+4]; call cube_thunk; add esp,4; inc eax; ret */
    static const uint8_t square[] = { 0x8B, 0x44, 0x24, 0x04, 0x0F, 0xAF, 0xC0, 0xC3 };
    static const uint8_t outer[] = {
        0xFF, 0x74, 0x24, 0x04, 0xE8, 0xF7, 0x00, 0x00, 0x00, 0x83, 0xC4, 0x04, 0x40, 0xC3
    };
    CHECK(p != NULL);
    if (!p) return;
    m = b32_process_mem(p);
    CHECK_EQ(b32_mem_map(m, code, 0x1000, B32_PROT_RWX), B32_OK);
    n.p = p; n.square = code; n.depth = n.max_depth = n.flush = 0;
    idx = b32_cpu_add_hle(b32_process_cpu(p), cube, &n);
    b32_mem_write(m, code, square, sizeof square);
    b32_mem_write(m, code + 0x10, outer, sizeof outer);
    /* call rel32 at code+0x14 ends at code+0x19; +0xF7 = code+0x110 */
    b32_mem_write(m, code + 0x110, thunk, b32_hle_thunk(thunk, idx, 0));

    args[0] = 5;
    CHECK_EQ(b32_process_call(p, code + 0x10, B32_CDECL, args, 1, &ret, NULL), B32_EXIT_NONE);
    CHECK_EQ(ret, 126);
    CHECK_EQ(n.max_depth, 1);
    /* a second call reuses cached blocks */
    args[0] = 3;
    CHECK_EQ(b32_process_call(p, code + 0x10, B32_CDECL, args, 1, &ret, NULL), B32_EXIT_NONE);
    CHECK_EQ(ret, 28);
    /* flushing code from inside the nested call must not break the outer run */
    n.flush = 1;
    args[0] = 2;
    CHECK_EQ(b32_process_call(p, code + 0x10, B32_CDECL, args, 1, &ret, NULL), B32_EXIT_NONE);
    CHECK_EQ(ret, 9);
    b32_process_destroy(p);
}

B32T_SUITE(b32t_hle) = {
    { "hle.thunk_bytes", t_thunk_bytes },
    { "hle.cdecl_and_stdcall", t_cdecl_and_stdcall },
    { "hle.request_exit", t_request_exit },
    { "hle.bad_index", t_bad_index },
    { "hle.nested_calls", t_nested_calls },
    B32T_END
};
