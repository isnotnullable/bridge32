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
    uint8_t  leaf;         /* fn never runs guest code: see b32_hle_entry */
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
    struct b32_heap *heap;           /* guest heap (heap.c), made on first use */
    struct b32_bridge *bridges;      /* typed host functions (bridge.c) */
    struct b32_win32 *win32;         /* built-in Windows imports (src/win32) */

    /* The return slot of the innermost host-to-guest call: guest frames at
     * or above it belong to an outer call, past host code. 0xFFFFFFFF when
     * no call is running. */
    uint32_t call_floor;
    /* Offered a guest fault (page fault, divide error, ...) during a
     * host-to-guest call; returns 1 when it redirected the guest to handle
     * it, and the run goes on. Set by the Windows layer (SEH). */
    int (*fault_hook)(b32_process *p, const b32_exit_info *info);

    char last_error[256];
};

void b32_proc_log(b32_process *p, b32_log_level lv, const char *fmt, ...);
void b32_proc_error(b32_process *p, const char *fmt, ...);

/* Lower-cases, strips any path and a trailing ".dll". out must hold 256. */
void b32_norm_dll(const char *in, char *out);

/* Registers an import (process.c); the latest registration of a name wins. */
b32_status b32_proc_add_import(b32_process *p, const char *dll, const char *name, uint16_t ordinal,
                               b32_hle_fn fn, void *user, uint16_t pop_bytes);
/* Marks the import registered last as a leaf function: it never runs
 * guest code, never ends the run and never changes guest memory mappings,
 * so translated code may call it without leaving host code. kind 2: it
 * also has nothing to do with the x87, neither the guest's state nor
 * x87 instructions of its own, so the guest's x87 state may stay in the
 * host's x87 across the call. kind 3: a call bridge function that does
 * not look at the guest's x87 state and at most returns a float, which
 * the bridge pushes; it may use the host's x87 itself. Otherwise kind
 * is 1. */
void b32_proc_last_import_leaf(b32_process *p, int kind);
/* A data import: the import resolves to addr itself. */
b32_status b32_proc_add_import_data(b32_process *p, const char *dll, const char *name, uint32_t addr);
/* Like b32_proc_resolve but returns 0 instead of making a stub, and never
 * loads anything (GetProcAddress). */
uint32_t b32_proc_lookup(b32_process *p, const char *dll, const char *name, uint16_t ordinal);
/* 1 when the host registered imports for this normalised DLL name. */
int b32_proc_has_dll(const b32_process *p, const char *key);
/* Runs a host-to-guest call whose return address sits at ret_slot, until
 * it reaches the sentinel: sets call_floor and offers faults to fault_hook.
 * When the call stops early, the exception chain (fs:[0]) is put back. */
b32_exit b32_proc_run_call(b32_process *p, uint32_t ret_slot, b32_exit_info *info);
/* Builds an HLE thunk in the thunk area; returns its guest address or 0. */
uint32_t b32_proc_new_thunk(b32_process *p, int hle_index, uint16_t pop_bytes);

/* Allocates zeroed guest memory from the loader heap. 0 on failure. */
uint32_t b32_proc_alloc(b32_process *p, uint32_t size, uint32_t align);

/* Resolves one import to a guest address. Never fails: anything it cannot
 * find becomes a stub that reports the call. */
uint32_t b32_proc_resolve(b32_process *p, const char *dll, const char *name, uint16_t ordinal, int depth);

/* Exports with a forwarding depth guard. */
uint32_t b32_module_export_depth(b32_module *m, const char *name, int depth);
uint32_t b32_module_export_ordinal_depth(b32_module *m, uint16_t ordinal, int depth);

/* The guest heap (heap.c). heap_id 0 is the process heap; other ids are
 * HeapCreate heaps, freed together by b32_heap_free_all. */
uint32_t  b32_heap_alloc(b32_process *p, uint32_t size, unsigned heap_id, int zero);
uint32_t  b32_heap_realloc(b32_process *p, uint32_t addr, uint32_t size, unsigned heap_id, int zero);
int       b32_heap_free(b32_process *p, uint32_t addr);       /* 0: not a heap block */
long long b32_heap_size(b32_process *p, uint32_t addr);       /* -1: not a heap block */
void      b32_heap_free_all(b32_process *p, unsigned heap_id);
void      b32_heap_destroy(b32_process *p);
void      b32_bridge_destroy(b32_process *p);
void      b32_win32_destroy(b32_process *p);

/* printf formatting (format.c). The format is host text (fmt, fmt_len) or,
 * when fmt is NULL, a guest string at fmt_guest. *va walks the guest
 * arguments and is left after the last one used. Returns the full length;
 * out gets at most size-1 bytes and a terminator (when size > 0). */
size_t b32_vformat(b32_process *p, char *out, size_t size, const char *fmt, size_t fmt_len,
                   uint32_t fmt_guest, uint32_t *va);

/* Signature check for b32_process_add_import_sig (bridge.c). */
int b32_sig_check(const char *text, b32_callconv cc);

/* Loads the image (pe.c). */
b32_status b32_pe_load(b32_process *p, const char *name, const void *data, size_t size,
                       unsigned flags, b32_module **out);

#endif
