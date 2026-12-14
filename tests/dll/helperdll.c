/*
 * Second test DLL: the target of testdll's forwarder, and an importer of
 * testdll, so loading it on demand exercises dependency resolution.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "testdll.h"

T_IMPORT int __cdecl t_add(int a, int b);

int __cdecl t2_plain(void) { return 77; }
int __cdecl t2_add(int a, int b) { return t_add(a, b) + 100; }

int __stdcall DllMain(void *module, unsigned long reason, void *reserved)
{
    (void)module; (void)reason; (void)reserved;
    return 1;
}
