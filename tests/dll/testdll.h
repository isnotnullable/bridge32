/*
 * Compiler glue shared by the test DLLs (MinGW gcc or MSVC, 32-bit).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef TESTDLL_H
#define TESTDLL_H

#include <stdint.h>

#define T_IMPORT __declspec(dllimport)

#ifdef _MSC_VER
#include <intrin.h>
#pragma section(".tls$AAA", read, write)
#pragma section(".tls$BBB", read, write)
#pragma section(".tls$ZZZ", read, write)
#pragma section(".rdata$T", read)
#define T_SECTION(s) __declspec(allocate(s))
#define T_TLS_DIR_SECTION __declspec(allocate(".rdata$T"))
static unsigned long t_read_fs(unsigned long off) { return __readfsdword(off); }
#else
#define T_SECTION(s) __attribute__((section(s), used))
#define T_TLS_DIR_SECTION __attribute__((used))
static inline unsigned long t_read_fs(unsigned long off)
{
    unsigned long v;
    __asm__ volatile("movl %%fs:(%1), %0" : "=r"(v) : "r"(off));
    return v;
}
#endif

#endif
