/*
 * A very small unit test framework: tests register themselves through a
 * table each file exports, and failures print file:line.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32TEST_H
#define B32TEST_H

#include "bridge32/types.h"
#include <stdio.h>

typedef struct { const char *name; void (*fn)(void); } b32t_case;

extern int b32t_failed;    /* set by a failing check in the current test */
extern long b32t_checks;

#define CHECK(cond) do { b32t_checks++; if (!(cond)) { \
    printf("    %s:%d: CHECK(%s) failed\n", __FILE__, __LINE__, #cond); b32t_failed = 1; } } while (0)

#define CHECK_EQ(a, b) do { unsigned long long va_ = (unsigned long long)(a), vb_ = (unsigned long long)(b); \
    b32t_checks++; if (va_ != vb_) { \
    printf("    %s:%d: %s == %s failed: 0x%llx != 0x%llx\n", __FILE__, __LINE__, #a, #b, va_, vb_); \
    b32t_failed = 1; } } while (0)

#define B32T_SUITE(name) const b32t_case name[]
#define B32T_END { 0, 0 }

#endif
