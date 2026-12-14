/*
 * Internal definitions for the process layer and the PE loader.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_PROCESS_H
#define B32_PROCESS_H

#include "../b32_internal.h"

#include <stdarg.h>

/* Fixed guest addresses. */
#define B32_SENTINEL_PAGE 0x7FFF0000u   /* never mapped readable: return address for host calls */
#define B32_PEB_ADDR      0x7FFDF000u
#define B32_TEB_ADDR      0x7FFDE000u

/* TEB offsets (32-bit layout) */
#define TEB_EXCEPTION_LIST 0x00
#define TEB_STACK_BASE     0x04
#define TEB_STACK_LIMIT    0x08
#define TEB_SELF           0x18
#define TEB_PID            0x20
#define TEB_TID            0x24
#define TEB_TLS_POINTER    0x2C
#define TEB_PEB            0x30
#define TEB_LAST_ERROR     0x34
#define PEB_IMAGE_BASE     0x08

#define B32_MAX_TLS_MODULES 64

typedef struct b32_import_entry {
    char    *dll;          /* normalised: lower case, no path, no ".dll" */
    char    *name;         /* NULL for ordinal-only */
    uint16_t ordinal;
    b32_hle_fn fn;
    void    *user;
    uint16_t pop_bytes;
    uint32_t thunk;        /* guest address once built, else 0 */
} b32_import_entry;

struct b32_module {
    b32_process *proc;
    char     *name;        /* as given or from the export table */
    char     *key;         /* normalised name for lookups */
    uint32_t  base, size, entry;
    uint32_t  pref_base;
    uint32_t  export_rva, export_size;
    uint32_t  tls_rva;     /* TLS directory, or 0 */
    int       tls_index;   /* -1 when the module has no TLS */
    int       initialised;
    b32_module *next;
};

struct b32_process {
    b32_mem *mem;
    b32_cpu *cpu;
    b32_process_config cfg;

    b32_module *modules;

    b32_import_entry *imports;
    int nimports, cap_imports;

    /* thunk area: HLE trampolines, 16 bytes each */
    uint32_t thunk_base, thunk_used, thunk_size;

    /* loader heap: a bump allocator for TLS blocks and loader data */
    uint32_t heap_base, heap_used, heap_size;

    uint32_t stack_base, stack_size;
    uint32_t tls_array;          /* guest array of per-module TLS block pointers */
    int      tls_count;

    struct missing_import *missing;  /* stubs for unresolved imports */

    char last_error[256];
};

void b32_proc_log(b32_process *p, b32_log_level lv, const char *fmt, ...);
void b32_proc_error(b32_process *p, const char *fmt, ...);

/* Lower-cases, strips any path and a trailing ".dll". out must hold 256. */
void b32_norm_dll(const char *in, char *out);

/* Allocates zeroed guest memory from the loader heap. 0 on failure. */
uint32_t b32_proc_alloc(b32_process *p, uint32_t size, uint32_t align);

/* Resolves one import to a guest address. Never fails: anything it cannot
 * find becomes a stub that reports the call. */
uint32_t b32_proc_resolve(b32_process *p, const char *dll, const char *name, uint16_t ordinal, int depth);

/* Exports with a forwarding depth guard. */
uint32_t b32_module_export_depth(b32_module *m, const char *name, int depth);
uint32_t b32_module_export_ordinal_depth(b32_module *m, uint16_t ordinal, int depth);

/* Loads the image (pe.c). */
b32_status b32_pe_load(b32_process *p, const char *name, const void *data, size_t size,
                       unsigned flags, b32_module **out);

#endif
