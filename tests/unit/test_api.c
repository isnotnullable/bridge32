/*
 * The calls for host functions and add-on modules: error text and the log,
 * the guest's last-error value, guest faults and checked access, exits
 * requested from a host function, destroy hooks, and the Windows layer's
 * handles and events. Written against the public header with
 * BRIDGE32_NO_DEPRECATED, so it also checks that the 1.0 names stand on
 * their own; kernel32 functions are reached the way a DLL reaches them.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#define BRIDGE32_NO_DEPRECATED
#include "b32test.h"
#include "bridge32/bridge32.h"
#include "b32_internal.h"
#include "loader/process.h"

#include <stdio.h>
#include <string.h>

#define WAIT_TIMEOUT 0x102u

typedef struct {
    char log[1024];
    int order[8];
    int norder;
} rec;

static void on_log(void *user, b32_log_level level, const char *msg)
{
    rec *r = (rec *)user;
    size_t n = strlen(r->log);
    snprintf(r->log + n, sizeof r->log - n, "%d:%s|", (int)level, msg);
}

static b32_process *make(rec *r, int win32)
{
    b32_process_config cfg;
    b32_process *p;
    memset(&cfg, 0, sizeof cfg);
    cfg.log = on_log;
    cfg.user = r;
    p = b32_process_create(&cfg);
    if (p && win32) CHECK_EQ(b32_process_add_win32(p, NULL), B32_OK);
    return p;
}

static b32_val U(uint32_t v) { b32_val x; memset(&x, 0, sizeof x); x.u = v; return x; }

static uint32_t k32(b32_process *p, const char *name, const char *sig, const b32_val *a)
{
    b32_val r;
    uint32_t fn = b32_proc_lookup(p, "kernel32.dll", name, 0);
    memset(&r, 0, sizeof r);
    CHECK(fn != 0);
    if (!fn) return 0;
    CHECK_EQ(b32_process_call_sig(p, fn, B32_CC_STDCALL, sig, a, &r, NULL), B32_EXIT_NONE);
    return r.u;
}

/* ---- messages ---------------------------------------------------------- */

static void t_messages(void)
{
    rec r;
    b32_process *p;
    memset(&r, 0, sizeof r);
    p = make(&r, 0);
    CHECK(p != NULL);
    if (!p) return;
    b32_process_log(p, B32_LOG_WARN, "socket %d: %s", 7, "no route");
    b32_process_set_error_text(p, "connect failed (%u)", 10061u);
    CHECK(!strcmp(b32_process_error_text(p), "connect failed (10061)"));
    CHECK(!strcmp(r.log, "2:socket 7: no route|3:connect failed (10061)|"));
    b32_process_destroy(p);
}

/* ---- last error -------------------------------------------------------- */

static void t_last_error(void)
{
    rec r;
    b32_process *p;
    b32_val a[1];
    memset(&r, 0, sizeof r);
    p = make(&r, 1);
    if (!p) return;
    b32_process_set_last_error(p, 10035u);              /* WSAEWOULDBLOCK */
    CHECK_EQ(k32(p, "GetLastError", "u()", NULL), 10035u);
    a[0] = U(183u);
    k32(p, "SetLastError", "v(u)", a);
    CHECK_EQ(b32_process_get_last_error(p), 183u);
    b32_process_destroy(p);
}

/* ---- faults, checked access and exits from a host function -------------- */

typedef struct { uint32_t addr; int write; int mode; b32_status st; uint32_t got; } fault_ctx;

static void host_access(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    fault_ctx *f = (fault_ctx *)user;
    (void)args;
    if (f->mode == 0) {
        f->st = f->write ? b32_process_write_u32(p, f->addr, 0x11223344u)
                         : (f->got = b32_process_read_u32(p, f->addr), B32_OK);
    } else {
        b32_process_set_error_text(p, "the host gave up");
        b32_process_request_exit(p, B32_EXIT_HOST);
    }
    ret->i = 5;
}

static void t_faults(void)
{
    rec r;
    b32_process *p;
    fault_ctx f;
    b32_exit_info info;
    b32_val ret;
    uint32_t cb, data, ro;
    uint8_t bytes[6];
    memset(&r, 0, sizeof r);
    p = make(&r, 0);
    if (!p) return;
    data = b32_process_malloc(p, 64);
    ro = b32_mem_find_free(b32_process_mem(p), 0x20000000u, B32_PAGE_SIZE);
    CHECK_EQ(b32_mem_map(b32_process_mem(p), ro, B32_PAGE_SIZE, B32_PROT_READ), B32_OK);

    /* outside guest code: copies and values */
    CHECK_EQ(b32_process_write_u32(p, data, 0xA1B2C3D4u), B32_OK);
    CHECK_EQ(b32_process_read_u32(p, data), 0xA1B2C3D4u);
    CHECK_EQ(b32_process_read_u16(p, data + 1), 0xB2C3u);
    CHECK_EQ(b32_process_read_u8(p, data + 3), 0xA1u);
    CHECK_EQ(b32_process_write_u16(p, data + 4, 0x5566u), B32_OK);
    CHECK_EQ(b32_process_write_u8(p, data + 6, 0x77u), B32_OK);
    CHECK_EQ(b32_process_read(p, data + 1, bytes, 6), B32_OK);
    CHECK(!memcmp(bytes, "\xC3\xB2\xA1\x66\x55\x77", 6));
    CHECK_EQ(b32_process_read(p, 0x10, NULL, 0), B32_OK);   /* size 0: nothing checked */

    memset(&f, 0, sizeof f);
    cb = b32_process_make_callback(p, B32_CC_CDECL, "i()", host_access, &f);
    CHECK(cb != 0);

    /* a good read inside a host function */
    f.addr = data;
    CHECK_EQ(b32_process_call_sig(p, cb, B32_CC_CDECL, "i()", NULL, &ret, &info), B32_EXIT_NONE);
    CHECK_EQ(f.got, 0xA1B2C3D4u);
    CHECK_EQ(ret.i, 5);

    /* reading page 0 faults the guest at that address */
    f.addr = 0x10;
    f.got = 1;
    CHECK_EQ(b32_process_call_sig(p, cb, B32_CC_CDECL, "i()", NULL, &ret, &info), B32_EXIT_PAGE_FAULT);
    CHECK_EQ(info.fault_addr, 0x10u);
    CHECK_EQ(info.write, 0);
    CHECK_EQ(f.got, 0u);
    CHECK(strstr(b32_process_error_text(p), "read of 00000010") != NULL);

    /* writing a read-only page */
    f.addr = ro + 8;
    f.write = 1;
    CHECK_EQ(b32_process_call_sig(p, cb, B32_CC_CDECL, "i()", NULL, &ret, &info), B32_EXIT_PAGE_FAULT);
    CHECK_EQ(info.fault_addr, ro + 8);
    CHECK_EQ(info.write, 1);
    CHECK_EQ(f.st, B32_ERR_FAULT);

    /* the process still works, and a host function can end the run */
    f.mode = 1;
    CHECK_EQ(b32_process_call_sig(p, cb, B32_CC_CDECL, "i()", NULL, &ret, &info), B32_EXIT_HOST);
    CHECK(!strcmp(b32_process_error_text(p), "the host gave up"));
    b32_process_destroy(p);
}

/* ---- handles, events and the end of the process ------------------------- */

static rec *closing;

static void close_obj(b32_process *p, void *obj)
{
    (void)p;
    closing->order[closing->norder++] = *(int *)obj;
}
static const b32_win32_handle_type sock_type = { "socket", close_obj };
static const b32_win32_handle_type other_type = { "other", NULL };

static void hook(b32_process *p, void *user)
{
    (void)p;
    closing->order[closing->norder++] = (int)(size_t)user;
}

static void t_handles(void)
{
    rec r;
    b32_process *p;
    b32_val a[2];
    int s1 = 1, s2 = 2;
    uint32_t h1, h2, ev;
    memset(&r, 0, sizeof r);
    closing = &r;

    /* without the Windows layer there is no table */
    p = make(&r, 0);
    if (!p) return;
    CHECK_EQ(b32_win32_handle_new(p, &sock_type, &s1), 0u);
    CHECK_EQ(b32_win32_event_new(p, 0, 0), 0u);
    CHECK_EQ(b32_win32_handle_close(p, 0x100u), B32_ERR_UNSUPPORTED);
    b32_process_destroy(p);

    p = make(&r, 1);
    if (!p) return;
    h1 = b32_win32_handle_new(p, &sock_type, &s1);
    h2 = b32_win32_handle_new(p, &sock_type, &s2);
    CHECK(h1 != 0 && h2 != 0 && h1 != h2);
    CHECK(b32_win32_handle_get(p, h1, &sock_type) == &s1);
    CHECK(b32_win32_handle_get(p, h1, &other_type) == NULL);
    CHECK(b32_win32_handle_get(p, h1 + 4000, &sock_type) == NULL);

    /* CloseHandle from the guest reaches the close function */
    a[0] = U(h1);
    CHECK_EQ(k32(p, "CloseHandle", "i(u)", a), 1u);
    CHECK_EQ(r.norder, 1);
    CHECK_EQ(r.order[0], 1);
    CHECK(b32_win32_handle_get(p, h1, &sock_type) == NULL);
    CHECK_EQ(b32_win32_handle_close(p, h1), B32_ERR_NOTFOUND);

    /* an auto-reset event the guest waits on */
    ev = b32_win32_event_new(p, 0, 0);
    CHECK(ev != 0);
    a[0] = U(ev);
    a[1] = U(0);
    CHECK_EQ(k32(p, "WaitForSingleObject", "u(uu)", a), WAIT_TIMEOUT);
    CHECK_EQ(b32_win32_event_set(p, ev), B32_OK);
    CHECK_EQ(k32(p, "WaitForSingleObject", "u(uu)", a), 0u);
    CHECK_EQ(k32(p, "WaitForSingleObject", "u(uu)", a), WAIT_TIMEOUT);
    /* SetEvent from the guest, ResetEvent from the host */
    CHECK_EQ(k32(p, "SetEvent", "i(u)", a), 1u);
    CHECK_EQ(b32_win32_event_reset(p, ev), B32_OK);
    CHECK_EQ(k32(p, "WaitForSingleObject", "u(uu)", a), WAIT_TIMEOUT);
    CHECK_EQ(b32_win32_event_set(p, h2), B32_ERR_NOTFOUND);   /* not an event */
    CHECK_EQ(b32_win32_handle_close(p, ev), B32_OK);

    /* at the end: open handles close first, then the hooks, newest first */
    CHECK_EQ(b32_process_on_destroy(p, hook, (void *)(size_t)10), B32_OK);
    CHECK_EQ(b32_process_on_destroy(p, hook, (void *)(size_t)11), B32_OK);
    r.norder = 0;
    b32_process_destroy(p);
    CHECK_EQ(r.norder, 3);
    CHECK_EQ(r.order[0], 2);
    CHECK_EQ(r.order[1], 11);
    CHECK_EQ(r.order[2], 10);
    closing = NULL;
}

B32T_SUITE(b32t_api) = {
    { "api.messages", t_messages },
    { "api.last_error", t_last_error },
    { "api.faults", t_faults },
    { "api.handles", t_handles },
    B32T_END
};
