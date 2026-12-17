/*
 * Internal definitions for the process layer and the PE loader.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_PROCESS_H
#define B32_PROCESS_H

#include "../b32_internal.h"
#include "../host.h"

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
    b32_raw_fn fn;
    void    *user;
    uint16_t pop_bytes;
    uint32_t thunk;        /* guest address once built, else 0 */
    uint8_t  leaf;         /* fn never runs guest code: see b32_hle_entry */
    uint8_t  park;         /* see b32_hle_entry */
    uint8_t  makes_threads; /* CreateThread and the like: see b32_process.may_thread */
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
    int       attached;          /* DLL_PROCESS_ATTACH is done */
    int       no_thread_calls;   /* DisableThreadLibraryCalls */
    b32_module *next;
};

/* One thread of the guest: the first (b32_process.main_thread, which
 * whatever host thread calls into the process runs on), one the guest made
 * with CreateThread, or a host thread that attached itself. Each has its
 * own CPU, stack, TEB and TLS blocks. See thread.c. */
enum { B32_THREAD_NEW = 0, B32_THREAD_RUNNING, B32_THREAD_DONE };

typedef struct b32_thread {
    b32_process *proc;
    b32_cpu *cpu;
    uint32_t teb;
    uint32_t stack_base, stack_size;
    uint32_t tls_array;          /* guest array of per-module TLS block pointers */
    int      tls_heap;           /* ... which, with its blocks, is from the guest heap */
    /* The return slot of the innermost host-to-guest call: guest frames at
     * or above it belong to an outer call, past host code. 0xFFFFFFFF when
     * no call is running. */
    uint32_t call_floor;
    uint32_t tid;
    int depth;                   /* calls into the process in progress (b32_proc_enter) */
    int unlocked;                /* inside b32_process_blocking_begin/end */
    int state;
    int kind;                    /* 0 main, 1 made by the guest, 2 an attached host thread */
    int refs;                    /* handles, and one while it runs */
    int suspend;                 /* CREATE_SUSPENDED / SuspendThread count */
    int exiting;                 /* ExitThread was called */
    int cdecl_start;             /* _beginthread: start is cdecl */
    uint32_t start, arg, exit_code;
    /* the Windows layer's per-thread state */
    uint32_t errno_addr;         /* its errno and _doserrno, or 0: the first thread's */
    uint32_t strtok_next;
    int seh_abnormal;            /* a __finally runs because of an unwind */
    struct b32_thread *next;     /* b32_process.threads */
} b32_thread;

struct b32_sched;

struct b32_process {
    b32_mem *mem;
    b32_cpu *cpu;                /* cur->cpu */
    b32_process_config cfg;

    /* Threads. Until a second thread exists (mt == 0) the process runs as
     * it always did: cur is &main_thread and nothing locks. After that the
     * threads take turns: one holds the process (sched) at a time, and cur
     * and cpu are that thread's. */
    b32_thread main_thread;
    b32_thread *cur;
    uint32_t teb;                /* cur->teb */
    b32_thread *threads;         /* every thread but the main one */
    int mt;
    /* Whether a second thread can be expected: a loaded module imports (or
     * looked up) a function that makes threads, or the process is
     * multithreaded already. While it is 0, critical sections keep no
     * record of who holds them, which costs a single-threaded DLL nothing;
     * it is a hint only, and the process works without it. */
    int may_thread;
    int dying;                   /* being destroyed, or ExitProcess: threads end */
    uint32_t next_tid;
    uint64_t uid;                /* never reused: names the process in thread-local data */
    struct b32_sched *sched;
    /* Called when a thread ends, before its memory goes (the Windows layer
     * releases what it owned). */
    void (*thread_exit_hook)(b32_process *p, b32_thread *t);

    b32_module *modules;

    b32_import_entry *imports;
    int nimports, cap_imports;

    /* thunk area: HLE trampolines, 16 bytes each */
    uint32_t thunk_base, thunk_used, thunk_size;

    /* loader heap: a bump allocator for TLS blocks and loader data */
    uint32_t heap_base, heap_used, heap_size;

    int      tls_count;

    struct missing_import *missing;  /* stubs for unresolved imports */
    struct b32_heap *heap;           /* guest heap (heap.c), made on first use */
    struct b32_bridge *bridges;      /* typed host functions (bridge.c) */
    struct b32_win32 *win32;         /* built-in Windows imports (src/win32) */

    /* Offered a guest fault (page fault, divide error, ...) during a
     * host-to-guest call; returns 1 when it redirected the guest to handle
     * it, and the run goes on. Set by the Windows layer (SEH). */
    int (*fault_hook)(b32_process *p, const b32_exit_info *info);

    char last_error[256];

    struct b32_destroy_hook *destroy_hooks;  /* b32_process_on_destroy, newest first */
};

/* Host pointer for [a, a+n) when every page allows the access (marking
 * code pages written to), else NULL after raising the guest fault
 * (b32_process_raise_fault). n may be 0: then a is not checked (api.c). */
uint8_t *b32_proc_check(b32_process *p, uint32_t a, uint32_t n, int write);
/* Runs and frees the b32_process_on_destroy hooks (api.c). */
void b32_proc_run_destroy_hooks(b32_process *p);

void b32_proc_log(b32_process *p, b32_log_level lv, const char *fmt, ...);
void b32_proc_error(b32_process *p, const char *fmt, ...);

/* Lower-cases, strips any path and a trailing ".dll". out must hold 256. */
void b32_norm_dll(const char *in, char *out);

/* Registers an import (process.c); the latest registration of a name wins. */
b32_status b32_proc_add_import(b32_process *p, const char *dll, const char *name, uint16_t ordinal,
                               b32_raw_fn fn, void *user, uint16_t pop_bytes);
/* Marks the import registered last as a leaf function: it never runs
 * guest code, never ends the run and never changes guest memory mappings,
 * so translated code may call it without leaving host code. kind 2: it
 * also has nothing to do with the x87, neither the guest's state nor
 * x87 instructions of its own, so the guest's x87 state may stay in the
 * host's x87 across the call. kind 3: a call bridge function that does
 * not look at the guest's x87 state and at most returns a float, which
 * the bridge pushes; it may use the host's x87 itself. kind 4: one of
 * those that does not use the host's x87 either, so that the guest's
 * state can stay there across it. Otherwise kind is 1. */
void b32_proc_last_import_leaf(b32_process *p, int kind);
/* Says whether the import registered last, a call bridge function that is
 * not a leaf, may be called with the guest's x87 state parked (see
 * b32_hle_entry). The built-in functions that look at guest state
 * directly are not. */
void b32_proc_last_import_park(b32_process *p, int park);
/* Lets translated code call the function behind HLE entry idx itself when
 * that is a call bridge function with only 32-bit stack arguments and
 * result (bridge.c). For leaves of kind 2. */
void b32_bridge_direct(b32_process *p, int idx);
/* Marks the import registered last as one that makes threads. */
void b32_proc_last_import_makes_threads(b32_process *p);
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

/* ---- threads (thread.c) --------------------------------------------------- */

/* Every public call that uses the process is bracketed by these: in a
 * multithreaded process the calling thread takes its turn (and cur becomes
 * it); otherwise they only count. They nest. */
void b32_proc_enter_mt(b32_process *p);
void b32_proc_leave_mt(b32_process *p);
B32_INLINE void b32_proc_enter(b32_process *p)
{
    if (B32_LIKELY(!p->mt)) p->main_thread.depth++;
    else b32_proc_enter_mt(p);
}
B32_INLINE void b32_proc_leave(b32_process *p)
{
    if (B32_LIKELY(!p->mt)) p->main_thread.depth--;
    else b32_proc_leave_mt(p);
}
/* Makes the process multithreaded (once). */
void b32_proc_go_mt(b32_process *p);
/* With the process held: lets the other threads run until b32_proc_notify
 * or for us microseconds (B32_FOREVER: no limit), whichever is first.
 * Returns 0 when the time ran out. May return early, so callers test what
 * they wait for again. */
int  b32_proc_block(b32_process *p, uint64_t us);
/* Wakes every thread in b32_proc_block. */
void b32_proc_notify(b32_process *p);
/* Lets the other threads run for us microseconds (0: a turn each, if any
 * wants one). */
void b32_proc_sleep(b32_process *p, uint64_t us);
/* A new guest thread that will call start(arg), stdcall or cdecl; it
 * starts once its suspend count is 0 (b32_proc_thread_resume). The caller
 * gets one reference. NULL on failure. */
b32_thread *b32_proc_thread_create(b32_process *p, uint32_t start, uint32_t arg, uint32_t stack_size,
                                   int suspended, int cdecl_start);
int  b32_proc_thread_resume(b32_process *p, b32_thread *t);   /* the previous count */
void b32_proc_thread_unref(b32_process *p, b32_thread *t);
/* The calling thread ends (ExitThread): 0 when it is not one the guest made. */
int  b32_proc_thread_exit(b32_process *p, uint32_t code);
/* Makes t end at its next instruction boundary. */
void b32_proc_thread_kill(b32_process *p, b32_thread *t, uint32_t code);
/* Ends every thread but the caller's (ExitProcess, destroy). */
void b32_proc_kill_all(b32_process *p);
void b32_sched_create(b32_process *p);
void b32_sched_destroy(b32_process *p);
/* For b32_process_destroy, whose caller holds the process: ends every
 * thread the guest made and waits for them; then frees what is left. */
void b32_proc_threads_stop(b32_process *p);
void b32_proc_threads_destroy(b32_process *p);

/* pe.c: gives thread t its block of module m's TLS data (all modules when
 * m is NULL), and tells every module of a thread's start or end
 * (DLL_THREAD_ATTACH 2, DLL_THREAD_DETACH 3) on the current thread. */
b32_status b32_pe_thread_tls(b32_process *p, b32_thread *t, b32_module *m);
void b32_pe_thread_notify(b32_process *p, uint32_t reason);

/* Loads the image (pe.c). */
b32_status b32_pe_load(b32_process *p, const char *name, const void *data, size_t size,
                       unsigned flags, b32_module **out);

#endif
