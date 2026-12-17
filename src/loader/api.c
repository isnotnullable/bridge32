/*
 * The calls host functions and add-on modules use to act on the guest the
 * way a Windows function would: the error text and the log, the guest's
 * last-error value, guest faults and checked guest memory access, and
 * hooks for the end of the process.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "process.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct b32_destroy_hook {
    b32_destroy_fn fn;
    void *user;
    struct b32_destroy_hook *next;
} b32_destroy_hook;

/* ---- messages ------------------------------------------------------------ */

void b32_process_set_error_text(b32_process *p, const char *fmt, ...)
{
    va_list ap;
    if (!p || !fmt) return;
    va_start(ap, fmt);
    vsnprintf(p->last_error, sizeof p->last_error, fmt, ap);
    va_end(ap);
    if (p->cfg.log) p->cfg.log(p->cfg.user, B32_LOG_ERROR, p->last_error);
}

void b32_process_log(b32_process *p, b32_log_level level, const char *fmt, ...)
{
    char buf[512];
    va_list ap;
    if (!p || !fmt || !p->cfg.log) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    p->cfg.log(p->cfg.user, level, buf);
}

/* ---- the end of the process ---------------------------------------------- */

b32_status b32_process_on_destroy(b32_process *p, b32_destroy_fn fn, void *user)
{
    b32_destroy_hook *h;
    if (!p || !fn) return B32_ERR_INVAL;
    h = (b32_destroy_hook *)malloc(sizeof *h);
    if (!h) return B32_ERR_NOMEM;
    h->fn = fn;
    h->user = user;
    h->next = p->destroy_hooks;
    p->destroy_hooks = h;
    return B32_OK;
}

void b32_proc_run_destroy_hooks(b32_process *p)
{
    while (p->destroy_hooks) {
        b32_destroy_hook *h = p->destroy_hooks;
        p->destroy_hooks = h->next;
        h->fn(p, h->user);
        free(h);
    }
}

/* ---- the calling guest thread --------------------------------------------- */

void b32_process_request_exit(b32_process *p, b32_exit reason)
{
    if (p && p->cpu) b32_cpu_request_exit(p->cpu, reason);
}

void b32_process_set_last_error(b32_process *p, uint32_t code)
{
    if (p && p->teb) b32_mem_write(p->mem, p->teb + TEB_LAST_ERROR, &code, 4);
}

uint32_t b32_process_get_last_error(b32_process *p)
{
    uint32_t v = 0;
    if (p && p->teb) b32_mem_read(p->mem, p->teb + TEB_LAST_ERROR, &v, 4);
    return v;
}

void b32_process_raise_fault(b32_process *p, uint32_t addr, int write)
{
    b32_cpu *c;
    if (!p || !p->cpu) return;
    c = p->cpu;
    if (c->exit.reason != B32_EXIT_NONE) return;   /* keep the first one */
    c->exit.reason = B32_EXIT_PAGE_FAULT;
    c->exit.fault_addr = addr;
    c->exit.write = write != 0;
    c->exit.exec = 0;
    c->exit.eip = c->eip;
    c->exit.hle_index = c->hle_cur;
    b32_proc_error(p, "%s of %08x in %s", write ? "write" : "read", (unsigned)addr,
                   c->hle_cur >= 0 ? "a host function the guest called" : "a host call");
}

/* ---- checked guest memory ------------------------------------------------- */

uint8_t *b32_proc_check(b32_process *p, uint32_t a, uint32_t n, int write)
{
    b32_mem *m = p->mem;
    uint32_t pg, last;
    uint8_t need = write ? B32_PF_W : B32_PF_R;
    if (!n) return m->base + a;
    if ((uint64_t)a + n > 0x100000000ull) { b32_process_raise_fault(p, a, write); return NULL; }
    last = (a + n - 1) >> 12;
    for (pg = a >> 12; pg <= last; pg++) {
        uint8_t f = m->pflags[pg];
        if (!(f & B32_PF_MAPPED) || !(f & need)) {
            b32_process_raise_fault(p, pg == a >> 12 ? a : pg << 12, write);
            return NULL;
        }
        if (write && (f & B32_PF_CODE)) b32_mem_code_written(m, pg);
    }
    return m->base + a;
}

b32_status b32_process_read(b32_process *p, uint32_t addr, void *dst, size_t size)
{
    const uint8_t *h;
    if (!p || (!dst && size)) return B32_ERR_INVAL;
    if (size > 0xFFFFFFFFu) { b32_process_raise_fault(p, addr, 0); return B32_ERR_FAULT; }
    h = b32_proc_check(p, addr, (uint32_t)size, 0);
    if (!h) return B32_ERR_FAULT;
    if (size) memcpy(dst, h, size);
    return B32_OK;
}

b32_status b32_process_write(b32_process *p, uint32_t addr, const void *src, size_t size)
{
    uint8_t *h;
    if (!p || (!src && size)) return B32_ERR_INVAL;
    if (size > 0xFFFFFFFFu) { b32_process_raise_fault(p, addr, 1); return B32_ERR_FAULT; }
    h = b32_proc_check(p, addr, (uint32_t)size, 1);
    if (!h) return B32_ERR_FAULT;
    if (size) memcpy(h, src, size);
    return B32_OK;
}

/* Guest memory is little-endian, and so are the hosts bridge32 runs on;
 * the bytes are put together by hand anyway, so nothing depends on it. */
uint8_t b32_process_read_u8(b32_process *p, uint32_t addr)
{
    uint8_t b = 0;
    b32_process_read(p, addr, &b, 1);
    return b;
}
uint16_t b32_process_read_u16(b32_process *p, uint32_t addr)
{
    uint8_t b[2] = { 0, 0 };
    b32_process_read(p, addr, b, 2);
    return (uint16_t)(b[0] | b[1] << 8);
}
uint32_t b32_process_read_u32(b32_process *p, uint32_t addr)
{
    uint8_t b[4] = { 0, 0, 0, 0 };
    b32_process_read(p, addr, b, 4);
    return (uint32_t)b[0] | (uint32_t)b[1] << 8 | (uint32_t)b[2] << 16 | (uint32_t)b[3] << 24;
}
b32_status b32_process_write_u8(b32_process *p, uint32_t addr, uint8_t v)
{
    return b32_process_write(p, addr, &v, 1);
}
b32_status b32_process_write_u16(b32_process *p, uint32_t addr, uint16_t v)
{
    uint8_t b[2];
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8);
    return b32_process_write(p, addr, b, 2);
}
b32_status b32_process_write_u32(b32_process *p, uint32_t addr, uint32_t v)
{
    uint8_t b[4];
    b[0] = (uint8_t)v; b[1] = (uint8_t)(v >> 8); b[2] = (uint8_t)(v >> 16); b[3] = (uint8_t)(v >> 24);
    return b32_process_write(p, addr, b, 4);
}
