/*
 * The Winsock add-on (addons/winsock) on a real DLL: tests/dll/netdll.c,
 * built by a 32-bit Windows compiler, runs its checks over the loopback
 * interface through the add-on and the built-in kernel32. Each of its
 * exports returns 0 or the line of the check that failed.
 *
 * Usage: b32_winsocktest DLL-DIR   (or set BRIDGE32_TEST_DLL_DIR)
 * Exits 77 (skipped) when no directory is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"
#include "bridge32/winsock.h"

#include <stdlib.h>
#include <string.h>

int b32t_failed;
long b32t_checks;

static const char *dll_dir;

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

typedef struct { b32_process *p; b32_module *m; } ctx;

static void my_htons(b32_process *p, void *user, const b32_val *a, b32_val *r);

static int setup_with(ctx *x, int override)
{
    char path[1024];
    b32_process_config pc;
    FILE *f;
    long n;
    void *data;
    b32_status st;

    memset(x, 0, sizeof *x);
    memset(&pc, 0, sizeof pc);
    pc.log = logger;
    x->p = b32_process_create(&pc);
    if (!x->p) return 0;
    if (b32_process_add_win32(x->p, NULL) != B32_OK) return 0;
    if (b32_winsock_add(x->p) != B32_OK) { printf("    b32_winsock_add failed\n"); return 0; }
    /* by name and by ordinal: MSVC's ws2_32.lib imports by ordinal */
    if (override && (b32_process_add_import_sig(x->p, "ws2_32", "htons", B32_CC_STDCALL, "u(u)", my_htons, NULL) != B32_OK ||
                     b32_process_add_import_ordinal_sig(x->p, "ws2_32", 9, B32_CC_STDCALL, "u(u)", my_htons, NULL) != B32_OK))
        return 0;
    snprintf(path, sizeof path, "%s/netdll.dll", dll_dir);
    f = fopen(path, "rb");
    if (!f) { printf("    cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(data); return 0; }
    fclose(f);
    st = b32_process_load(x->p, "netdll.dll", data, (size_t)n, 0, &x->m);
    free(data);
    if (st != B32_OK) printf("    load: %s\n", b32_process_error_text(x->p));
    return st == B32_OK;
}

static int setup(ctx *x) { return setup_with(x, 0); }

static void teardown(ctx *x)
{
    b32_process_destroy(x->p);
}

/* Runs one export; 0 when all its checks passed. */
static int run(ctx *x, const char *name)
{
    uint32_t r = 0, fn = b32_module_export(x->m, name);
    b32_exit e;
    if (!fn) { printf("    no export %s\n", name); return -1; }
    e = b32_process_call(x->p, fn, B32_CC_CDECL, NULL, 0, &r, NULL);
    if (e != B32_EXIT_NONE) { printf("    %s: exit %d: %s\n", name, (int)e, b32_process_error_text(x->p)); return -1; }
    if (r && strcmp(name, "net_htons") != 0) printf("    %s: check at netdll.c:%u failed\n", name, (unsigned)r);
    return (int)r;
}

/* Every group in one process, after WSAStartup, in order. */
static void group(const char *name)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(run(&x, "net_startup"), 0);
    CHECK_EQ(run(&x, name), 0);
    CHECK_EQ(run(&x, "net_cleanup"), 0);
    teardown(&x);
}

static void t_startup(void) { group("net_text"); }
static void t_udp(void) { group("net_udp"); }
static void t_select(void) { group("net_select"); }
static void t_tcp(void) { group("net_tcp"); }
static void t_refused(void) { group("net_refused"); }
static void t_names(void) { group("net_names"); }
static void t_wsock32(void) { group("net_wsock32"); }
static void t_thread(void) { group("net_thread"); }

/* A host override after the add-on wins, as for any import. */
static void my_htons(b32_process *p, void *user, const b32_val *a, b32_val *r)
{
    (void)p; (void)user; (void)a;
    r->u = 0x4242;
}

/* A socket is a Windows-layer handle: the add-on needs that layer. */
static void t_needs_win32(void)
{
    b32_process *p = b32_process_create(NULL);
    CHECK(p != NULL);
    if (!p) return;
    CHECK_EQ(b32_winsock_add(p), B32_ERR_UNSUPPORTED);
    b32_process_destroy(p);
}

static void t_override(void)
{
    ctx x;
    if (!setup_with(&x, 1)) { CHECK(0); return; }
    CHECK_EQ(run(&x, "net_htons"), 0x4242);
    teardown(&x);
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(run(&x, "net_htons"), 0x0201);
    teardown(&x);
}

int main(int argc, char **argv)
{
    static const struct { const char *name; void (*fn)(void); } tests[] = {
        { "text", t_startup }, { "udp", t_udp }, { "select", t_select }, { "tcp", t_tcp },
        { "refused", t_refused }, { "names", t_names }, { "wsock32", t_wsock32 }, { "thread", t_thread },
        { "override", t_override }, { "needs_win32", t_needs_win32 },
    };
    int failed = 0;
    unsigned i;
    setvbuf(stdout, NULL, _IONBF, 0);
    dll_dir = argc > 1 ? argv[1] : getenv("BRIDGE32_TEST_DLL_DIR");
    if (!dll_dir || !*dll_dir) { printf("no test DLL directory: skipped\n"); return 77; }
    for (i = 0; i < sizeof tests / sizeof tests[0]; i++) {
        b32t_failed = 0;
        printf("run  %s\n", tests[i].name);
        tests[i].fn();
        if (b32t_failed) { failed++; printf("FAIL %s\n", tests[i].name); }
        else printf("ok   %s\n", tests[i].name);
    }
    printf("%u tests, %d failed, %ld checks\n", (unsigned)(sizeof tests / sizeof tests[0]), failed, b32t_checks);
    return failed ? 1 : 0;
}
