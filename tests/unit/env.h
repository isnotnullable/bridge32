/*
 * A ready-made guest environment for unit tests.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Layout: code at PROG_ORG (RWX, 8 KiB), stack 0x100000-0x110000 with esp at
 * 0x10F000, data at 0x500000 (64 KiB), 0x600000 (256 KiB), 0x700000 (4 KiB).
 */
#ifndef B32_TEST_ENV_H
#define B32_TEST_ENV_H

#include "bridge32/bridge32.h"
#include "progs.h"

#include <stddef.h>
#include <string.h>

#define ENV_ESP 0x10F000u

typedef struct { b32_mem *m; b32_cpu *c; } env;

static inline int env_init(env *e)
{
    e->m = b32_mem_create();
    if (!e->m) return 0;
    if (b32_mem_map(e->m, PROG_ORG, 0x2000, B32_PROT_RWX) ||
        b32_mem_map(e->m, 0x100000, 0x10000, B32_PROT_RW) ||
        b32_mem_map(e->m, 0x500000, 0x10000, B32_PROT_RW) ||
        b32_mem_map(e->m, 0x600000, 0x40000, B32_PROT_RW) ||
        b32_mem_map(e->m, 0x700000, 0x1000, B32_PROT_RW))
        return 0;
    e->c = b32_cpu_create(e->m);
    return e->c != NULL;
}

static inline void env_free(env *e)
{
    b32_cpu_destroy(e->c);
    b32_mem_destroy(e->m);
}

static inline void env_load(env *e, const uint8_t *code, size_t n)
{
    b32_mem_write(e->m, PROG_ORG, code, n);
    b32_cpu_reset(e->c);
    b32_cpu_set_reg(e->c, B32_ESP, ENV_ESP);
    b32_cpu_set_eip(e->c, PROG_ORG);
}

/* Loads and runs a program until it stops (normally at its int3). */
static inline b32_exit env_run(env *e, const uint8_t *code, size_t n, b32_exit_info *info)
{
    env_load(e, code, n);
    return b32_cpu_run(e->c, 10000000, info);
}

#define RUN(e, prog, info) env_run(e, prog, sizeof prog, info)
#define REG(e, r) b32_cpu_get_reg((e)->c, B32_##r)

static inline uint32_t env_rd32(env *e, uint32_t a)
{
    uint32_t v = 0;
    b32_mem_read(e->m, a, &v, 4);
    return v;
}

#endif
