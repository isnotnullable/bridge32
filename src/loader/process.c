/*
 * The process: guest memory and CPU plus the pieces Windows code expects to
 * find around it (a stack, TEB and PEB), the import registry with its HLE
 * thunks, and host-to-guest calls.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "process.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>

#define THUNK_SLOT 16u

typedef struct missing_import { b32_process *p; struct missing_import *next; char what[300]; } missing_import;

/* ---- messages ------------------------------------------------------------ */

void b32_proc_log(b32_process *p, b32_log_level lv, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!p->cfg.log) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    p->cfg.log(p->cfg.user, lv, buf);
}

void b32_proc_error(b32_process *p, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(p->last_error, sizeof p->last_error, fmt, ap);
    va_end(ap);
    if (p->cfg.log) p->cfg.log(p->cfg.user, B32_LOG_ERROR, p->last_error);
}

const char *b32_process_error_text(const b32_process *p) { return p->last_error; }

void b32_norm_dll(const char *in, char *out)
{
    const char *s = in, *q;
    size_t n, i;
    for (q = in; *q; q++) if (*q == '/' || *q == '\\' || *q == ':') s = q + 1;
    n = strlen(s);
    if (n >= 4 && (s[n - 4] == '.') && tolower((unsigned char)s[n - 3]) == 'd' &&
        tolower((unsigned char)s[n - 2]) == 'l' && tolower((unsigned char)s[n - 1]) == 'l')
        n -= 4;
    if (n > 255) n = 255;
    for (i = 0; i < n; i++) out[i] = (char)tolower((unsigned char)s[i]);
    out[n] = 0;
}

static char *dupstr(const char *s)
{
    size_t n = strlen(s) + 1;
    char *d = (char *)malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

/* ---- guest memory helpers ------------------------------------------------ */

static uint32_t map_anywhere(b32_mem *m, uint32_t hint, uint32_t size, int prot)
{
    uint32_t a = b32_mem_find_free(m, hint, size);
    if (!a || b32_mem_map(m, a, size, prot) != B32_OK) return 0;
    return a;
}

static void wr32(b32_process *p, uint32_t a, uint32_t v) { b32_mem_write(p->mem, a, &v, 4); }

uint32_t b32_proc_alloc(b32_process *p, uint32_t size, uint32_t align)
{
    uint32_t a;
    if (align < 4) align = 4;
    a = (p->heap_base + p->heap_used + align - 1) & ~(align - 1);
    if (a + size > p->heap_base + p->heap_size || a + size < a) {
        b32_proc_error(p, "loader heap exhausted (%u bytes requested)", (unsigned)size);
        return 0;
    }
    p->heap_used = a + size - p->heap_base;
    return a;
}

uint32_t b32_proc_new_thunk(b32_process *p, int hle_index, uint16_t pop_bytes)
{
    uint8_t code[THUNK_SLOT];
    uint32_t a;
    if (p->thunk_used + THUNK_SLOT > p->thunk_size) {
        b32_proc_error(p, "out of import thunks");
        return 0;
    }
    a = p->thunk_base + p->thunk_used;
    p->thunk_used += THUNK_SLOT;
    memset(code, 0xCC, sizeof code);
    b32_hle_thunk(code, hle_index, pop_bytes);
    b32_mem_write(p->mem, a, code, sizeof code);
    return a;
}

/* ---- create / destroy ---------------------------------------------------- */

b32_process *b32_process_create(const b32_process_config *cfg)
{
    b32_process *p = (b32_process *)calloc(1, sizeof *p);
    uint32_t teb = B32_TEB_ADDR, peb = B32_PEB_ADDR;
    if (!p) return NULL;
    if (cfg) p->cfg = *cfg;
    if (!p->cfg.stack_size) p->cfg.stack_size = 1u << 20;
    p->cfg.stack_size = (p->cfg.stack_size + 0xFFFFu) & ~0xFFFFu;

    p->cur = &p->main_thread;
    p->main_thread.proc = p;
    p->main_thread.state = B32_THREAD_RUNNING;
    p->main_thread.refs = 1;
    p->main_thread.teb = p->teb = teb;
    p->main_thread.tid = p->next_tid = 0x1004;
    b32_sched_create(p);
    if (!p->sched) goto fail;

    p->mem = b32_mem_create();
    if (!p->mem) goto fail;
    p->cpu = b32_cpu_create(p->mem);
    if (!p->cpu) goto fail;
    p->main_thread.cpu = p->cpu;

    /* The sentinel page is mapped with no access so nothing else lands
     * there; reaching it as eip ends a host call. */
    if (b32_mem_map(p->mem, B32_SENTINEL_PAGE, B32_PAGE_SIZE, B32_PROT_NONE) != B32_OK) goto fail;
    b32_cpu_set_sentinel(p->cpu, B32_SENTINEL_PAGE);
    p->main_thread.call_floor = 0xFFFFFFFFu;

    if (b32_mem_map(p->mem, teb, B32_PAGE_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(p->mem, peb, B32_PAGE_SIZE, B32_PROT_RW) != B32_OK) goto fail;

    p->main_thread.stack_size = p->cfg.stack_size;
    p->main_thread.stack_base = map_anywhere(p->mem, 0x00010000u, p->cfg.stack_size, B32_PROT_RW);
    p->heap_size = 4u << 20;
    p->heap_base = map_anywhere(p->mem, 0x00400000u, p->heap_size, B32_PROT_RW);
    p->thunk_size = 256u * 1024u;
    p->thunk_base = map_anywhere(p->mem, 0x7F000000u, p->thunk_size, B32_PROT_RX);
    if (!p->main_thread.stack_base || !p->heap_base || !p->thunk_base) goto fail;

    p->main_thread.tls_array = b32_proc_alloc(p, 4 * B32_MAX_TLS_MODULES, 16);

    wr32(p, teb + TEB_EXCEPTION_LIST, 0xFFFFFFFFu);
    wr32(p, teb + TEB_STACK_BASE, p->main_thread.stack_base + p->main_thread.stack_size);
    wr32(p, teb + TEB_STACK_LIMIT, p->main_thread.stack_base);
    wr32(p, teb + TEB_SELF, teb);
    wr32(p, teb + TEB_PID, 0x1000);
    wr32(p, teb + TEB_TID, p->main_thread.tid);
    wr32(p, teb + TEB_TLS_POINTER, p->main_thread.tls_array);
    wr32(p, teb + TEB_PEB, peb);

    b32_cpu_set_seg_base(p->cpu, B32_FS, teb);
    /* Windows starts threads with the x87 at 53-bit precision, not finit's 64 */
    p->cpu->fpu.cw = 0x027F;
    b32_cpu_set_reg(p->cpu, B32_ESP, p->main_thread.stack_base + p->main_thread.stack_size - 64);
    b32_cpu_set_eip(p->cpu, B32_SENTINEL_PAGE);
    snprintf(p->last_error, sizeof p->last_error, "no error");
    return p;

fail:
    b32_process_destroy(p);
    return NULL;
}

void b32_process_destroy(b32_process *p)
{
    b32_module *m, *n;
    int i;
    if (!p) return;
    /* the other threads end first: the calling thread holds the process
     * from here to the end */
    if (p->sched && p->mem && p->main_thread.cpu) {
        b32_proc_enter(p);
        b32_proc_threads_stop(p);
    }
    for (m = p->modules; m; m = n) {
        n = m->next;
        free(m->name);
        free(m->key);
        free(m);
    }
    for (i = 0; i < p->nimports; i++) {
        free(p->imports[i].dll);
        free(p->imports[i].name);
    }
    free(p->imports);
    while (p->missing) {
        struct missing_import *n2 = p->missing->next;
        free(p->missing);
        p->missing = n2;
    }
    b32_win32_destroy(p);      /* closes the handles of threads */
    if (p->sched && p->mem && p->main_thread.cpu) {
        b32_proc_threads_destroy(p);
        p->cur = &p->main_thread;
        p->teb = p->main_thread.teb;
        p->cpu = p->main_thread.cpu;
    }
    b32_proc_run_destroy_hooks(p);
    b32_heap_destroy(p);
    b32_bridge_destroy(p);
    if (p->main_thread.cpu) b32_cpu_destroy(p->main_thread.cpu);
    if (p->mem) b32_mem_destroy(p->mem);
    b32_sched_destroy(p);
    free(p);
}

b32_cpu *b32_process_cpu(b32_process *p) { return p->cpu; }
b32_mem *b32_process_mem(b32_process *p) { return p->mem; }

/* ---- import registry ----------------------------------------------------- */

b32_status b32_proc_add_import(b32_process *p, const char *dll, const char *name, uint16_t ordinal,
                             b32_raw_fn fn, void *user, uint16_t pop_bytes)
{
    b32_import_entry *e;
    char key[256];
    if (!p || !dll) return B32_ERR_INVAL;
    if (p->nimports == p->cap_imports) {
        int cap = p->cap_imports ? p->cap_imports * 2 : 64;
        b32_import_entry *n = (b32_import_entry *)realloc(p->imports, (size_t)cap * sizeof *n);
        if (!n) return B32_ERR_NOMEM;
        p->imports = n;
        p->cap_imports = cap;
    }
    b32_norm_dll(dll, key);
    e = &p->imports[p->nimports];
    memset(e, 0, sizeof *e);
    e->dll = dupstr(key);
    e->name = name ? dupstr(name) : NULL;
    if (!e->dll || (name && !e->name)) { free(e->dll); free(e->name); return B32_ERR_NOMEM; }
    e->ordinal = ordinal;
    e->fn = fn;
    e->user = user;
    e->pop_bytes = pop_bytes;
    p->nimports++;
    return B32_OK;
}

b32_status b32_process_add_import(b32_process *p, const char *dll, const char *name,
                                  b32_raw_fn fn, void *user, uint16_t pop_bytes)
{
    if (!name || !fn) return B32_ERR_INVAL;
    return b32_proc_add_import(p, dll, name, 0, fn, user, pop_bytes);
}

b32_status b32_process_add_import_ordinal(b32_process *p, const char *dll, uint16_t ordinal,
                                          b32_raw_fn fn, void *user, uint16_t pop_bytes)
{
    if (!fn) return B32_ERR_INVAL;
    return b32_proc_add_import(p, dll, NULL, ordinal, fn, user, pop_bytes);
}

static int dll_has_imports(const b32_process *p, const char *key)
{
    int i;
    for (i = 0; i < p->nimports; i++) if (!strcmp(p->imports[i].dll, key)) return 1;
    return 0;
}

static b32_import_entry *find_import(b32_process *p, const char *key, const char *name, uint16_t ordinal)
{
    int i;
    /* the latest registration wins, so a host can override a built-in */
    for (i = p->nimports - 1; i >= 0; i--) {
        b32_import_entry *e = &p->imports[i];
        if (strcmp(e->dll, key)) continue;
        if (name && e->name && !strcmp(e->name, name)) return e;
        if (!name && !e->name && e->ordinal == ordinal) return e;
    }
    return NULL;
}

void b32_proc_last_import_park(b32_process *p, int park)
{
    if (p && p->nimports > 0) p->imports[p->nimports - 1].park = (uint8_t)park;
}

void b32_proc_last_import_leaf(b32_process *p, int kind)
{
    if (p && p->nimports > 0) p->imports[p->nimports - 1].leaf = kind;
}

void b32_proc_last_import_makes_threads(b32_process *p)
{
    if (p && p->nimports > 0) p->imports[p->nimports - 1].makes_threads = 1;
}

/* The guest address of a registered import: its thunk, built on first use,
 * or the address of a data import. */
static uint32_t import_addr(b32_process *p, b32_import_entry *e)
{
    if (e->makes_threads) p->may_thread = 1;
    if (!e->thunk && e->fn) {
        int idx = b32_cpu_add_hle(p->cpu, e->fn, e->user);
        if (idx >= 0) {
            p->cpu->hle[idx].leaf = e->leaf;   /* the table all threads' CPUs share */
            p->cpu->hle[idx].park = e->park;
            if (e->leaf == 2) b32_bridge_direct(p, idx);
            e->thunk = b32_proc_new_thunk(p, idx, e->pop_bytes);
        }
    }
    return e->thunk;
}

/* A stub for an import nobody provides: log it and stop the run. */

static void missing_called(b32_cpu *cpu, void *user)
{
    missing_import *mi = (missing_import *)user;
    b32_proc_error(mi->p, "guest called unimplemented import %s", mi->what);
    b32_cpu_request_exit(cpu, B32_EXIT_UNIMPLEMENTED);
}

static uint32_t missing_stub(b32_process *p, const char *dll, const char *name, uint16_t ordinal)
{
    missing_import *mi = (missing_import *)calloc(1, sizeof *mi);
    int idx;
    if (!mi) return 0;
    mi->p = p;
    mi->next = p->missing;
    p->missing = mi;
    if (name) snprintf(mi->what, sizeof mi->what, "%s!%s", dll, name);
    else snprintf(mi->what, sizeof mi->what, "%s!#%u", dll, (unsigned)ordinal);
    idx = b32_cpu_add_hle(p->cpu, missing_called, mi);
    if (idx < 0) return 0;
    b32_proc_log(p, B32_LOG_WARN, "unresolved import %s (stubbed)", mi->what);
    return b32_proc_new_thunk(p, idx, 0);
}

/* ---- resolution ---------------------------------------------------------- */

b32_module *b32_process_find_module(b32_process *p, const char *name)
{
    char key[256];
    b32_module *m;
    if (!p || !name) return NULL;
    b32_norm_dll(name, key);
    for (m = p->modules; m; m = m->next) if (!strcmp(m->key, key)) return m;
    return NULL;
}

uint32_t b32_proc_resolve(b32_process *p, const char *dll, const char *name, uint16_t ordinal, int depth)
{
    char key[256];
    b32_module *m;
    b32_import_entry *e;

    b32_norm_dll(dll, key);
    if (depth > 8) {
        b32_proc_log(p, B32_LOG_WARN, "forwarder chain too deep at %s", dll);
        return missing_stub(p, dll, name, ordinal);
    }

    m = b32_process_find_module(p, key);
    if (!m && !dll_has_imports(p, key) && p->cfg.find_dll) {
        const void *data = NULL;
        size_t size = 0;
        if (p->cfg.find_dll(p->cfg.user, dll, &data, &size) && data) {
            b32_proc_log(p, B32_LOG_INFO, "loading dependency %s", dll);
            if (b32_pe_load(p, dll, data, size, 0, &m) != B32_OK) m = NULL;
            if (p->cfg.release_dll) p->cfg.release_dll(p->cfg.user, data);
        }
    }
    if (m) {
        uint32_t a = name ? b32_module_export_depth(m, name, depth + 1)
                          : b32_module_export_ordinal_depth(m, ordinal, depth + 1);
        if (a) return a;
    }

    e = find_import(p, key, name, ordinal);
    if (e && import_addr(p, e)) return e->thunk;
    return missing_stub(p, dll, name, ordinal);
}

uint32_t b32_proc_lookup(b32_process *p, const char *dll, const char *name, uint16_t ordinal)
{
    char key[256];
    b32_module *m;
    b32_import_entry *e;
    b32_norm_dll(dll, key);
    m = b32_process_find_module(p, key);
    if (m) {
        uint32_t a = name ? b32_module_export(m, name) : b32_module_export_ordinal(m, ordinal);
        if (a) return a;
    }
    e = find_import(p, key, name, ordinal);
    return e ? import_addr(p, e) : 0;
}

int b32_proc_has_dll(const b32_process *p, const char *key) { return dll_has_imports(p, key); }

b32_status b32_proc_add_import_data(b32_process *p, const char *dll, const char *name, uint32_t addr)
{
    b32_status s = b32_proc_add_import(p, dll, name, 0, NULL, NULL, 0);
    if (s == B32_OK) p->imports[p->nimports - 1].thunk = addr;
    return s;
}

/* ---- host-to-guest calls ------------------------------------------------- */

b32_exit b32_proc_run_call(b32_process *p, uint32_t ret_slot, b32_exit_info *info)
{
    /* other threads get their turns inside b32_cpu_run (see thread.c), but
     * whenever this one runs, cur is t again */
    b32_thread *t = p->cur;
    uint32_t saved = t->call_floor, chain = 0;
    b32_exit r;
    b32_mem_read(p->mem, t->teb, &chain, 4);
    t->call_floor = ret_slot;
    for (;;) {
        r = b32_cpu_run(t->cpu, 0, info);
        if (r == B32_EXIT_SENTINEL || !p->fault_hook) break;
        if (r != B32_EXIT_PAGE_FAULT && r != B32_EXIT_DE && r != B32_EXIT_UD && r != B32_EXIT_GP &&
            r != B32_EXIT_INT && r != B32_EXIT_FPU && r != B32_EXIT_SIMD)
            break;
        if (!p->fault_hook(p, info)) break;
    }
    /* a call that did not return leaves no exception handlers behind */
    if (r != B32_EXIT_SENTINEL) b32_mem_write(p->mem, t->teb, &chain, 4);
    t->call_floor = saved;
    return r;
}

b32_exit b32_process_call(b32_process *p, uint32_t fn, b32_callconv cc,
                          const uint32_t *args, unsigned nargs,
                          uint32_t *ret, b32_exit_info *info)
{
    b32_cpu *c;
    uint32_t saved_r[8], saved_eip, saved_flags, sp;
    b32_exit_info local;
    b32_exit r;
    unsigned i;
    (void)cc;   /* both conventions: the caller's esp is restored either way */

    b32_proc_enter(p);
    c = p->cpu;

    for (i = 0; i < 8; i++) saved_r[i] = b32_cpu_get_reg(c, (b32_reg)i);
    saved_eip = b32_cpu_get_eip(c);
    saved_flags = b32_cpu_get_eflags(c);

    sp = saved_r[B32_ESP];
    for (i = nargs; i > 0; i--) {
        sp -= 4;
        if (b32_mem_write(p->mem, sp, &args[i - 1], 4) != B32_OK) goto bad_stack;
    }
    sp -= 4;
    {
        uint32_t ra = B32_SENTINEL_PAGE;
        if (b32_mem_write(p->mem, sp, &ra, 4) != B32_OK) goto bad_stack;
    }
    b32_cpu_set_reg(c, B32_ESP, sp);
    b32_cpu_set_eip(c, fn);

    r = b32_proc_run_call(p, sp, &local);
    if (r == B32_EXIT_SENTINEL) {
        if (ret) *ret = b32_cpu_get_reg(c, B32_EAX);
        r = B32_EXIT_NONE;
        local.reason = B32_EXIT_NONE;
    } else if (!p->cur->exiting && !p->dying) {
        b32_proc_log(p, B32_LOG_ERROR, "call to %08x stopped: exit %d at eip %08x",
                     (unsigned)fn, (int)r, (unsigned)local.eip);
    }
    if (info) *info = local;

    for (i = 0; i < 8; i++) b32_cpu_set_reg(c, (b32_reg)i, saved_r[i]);
    b32_cpu_set_eip(c, saved_eip);
    b32_cpu_set_eflags(c, saved_flags);
    b32_proc_leave(p);
    return r;

bad_stack:
    memset(&local, 0, sizeof local);
    local.hle_index = -1;
    local.reason = B32_EXIT_PAGE_FAULT;
    local.fault_addr = sp;
    local.write = 1;
    if (info) *info = local;
    b32_proc_leave(p);
    return B32_EXIT_PAGE_FAULT;
}
