/*
 * Test DLL for the PE loader. Built without a C runtime as a 32-bit DLL
 * (MinGW i686 or MSVC Win32), so the loader sees exactly what is written
 * here: relocations, named and ordinal-only exports, a forwarder, imports
 * by name and by ordinal, a kernel32 import, a TLS directory with a
 * callback, and a DllMain.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "testdll.h"

T_IMPORT int __cdecl host_twice(int x);
T_IMPORT int __cdecl host_seven(void);
T_IMPORT unsigned long __stdcall GetTickCount(void);

/* ---- TLS directory, written by hand since there is no CRT ---------------- */

T_SECTION(".tls$AAA") char _tls_start = 0;
T_SECTION(".tls$BBB") int tls_value = 1234;
T_SECTION(".tls$ZZZ") char _tls_end = 0;
unsigned long _tls_index = 0;

int t_tls_callbacks = 0;

static int *tls_slot(void)
{
    char **array = (char **)(uintptr_t)t_read_fs(0x2C);
    return (int *)(array[_tls_index] + ((char *)&tls_value - &_tls_start));
}

static void __stdcall tls_callback(void *module, unsigned long reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 1) {
        *tls_slot() += 1;
        t_tls_callbacks++;
    }
}

typedef void (__stdcall *tls_cb)(void *, unsigned long, void *);
static tls_cb tls_callback_list[2] = { tls_callback, 0 };

/* The linker finds this by name and points the TLS data directory at it. */
T_TLS_DIR_SECTION const struct {
    void *start, *end, *index, *callbacks;
    unsigned long zero_fill, characteristics;
} _tls_used = { &_tls_start, &_tls_end, &_tls_index, tls_callback_list, 0, 0 };

/* ---- exports ------------------------------------------------------------- */

int t_counter = 0;
#ifdef _MSC_VER
int t_no_forwarder = 1;   /* exported in place of t_fwd: see CMakeLists.txt */
#endif
int t_attach_count = 0;
static const char hello[] = "hello from testdll";
const char *t_hello = hello;

int __cdecl t_add(int a, int b) { return a + b; }
int __stdcall t_mul(int a, int b) { return a * b; }
int __cdecl t_by_ordinal(void) { return 42 + t_counter; }
int __cdecl t_tls_value(void) { return *tls_slot(); }
int __cdecl t_call_host(int x) { t_counter++; return host_twice(x) + 1; }
int __cdecl t_call_ordinal(void) { return host_seven(); }
unsigned long __cdecl t_tick(void) { return GetTickCount(); }

int __stdcall DllMain(void *module, unsigned long reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 1) t_attach_count++;
    return 1;
}
