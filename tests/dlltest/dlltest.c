/*
 * Loads the test DLLs from tests/dll (built by a 32-bit Windows compiler)
 * and checks what a real linker's output needs: exports by name, by
 * ordinal and through a forwarder, imports from the host by name and by
 * ordinal, a dependency found through find_dll, relocation, TLS with a
 * callback, and DllMain.
 *
 * Usage: b32_dlltest DLL-DIR   (or set BRIDGE32_TEST_DLL_DIR)
 * Exits 77 (skipped) when no directory is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"

#include <stdlib.h>
#include <string.h>

int b32t_failed;
long b32t_checks;

static const char *dll_dir;
static int verbose;

typedef struct { void *data; size_t size; } blob;

static int read_file(const char *name, blob *b)
{
    char path[1024];
    FILE *f;
    long n;
    snprintf(path, sizeof path, "%s/%s", dll_dir, name);
    f = fopen(path, "rb");
    if (!f) return 0;
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    b->data = malloc(n > 0 ? (size_t)n : 1);
    b->size = (size_t)n;
    if (!b->data || fread(b->data, 1, b->size, f) != b->size) { fclose(f); free(b->data); return 0; }
    fclose(f);
    return 1;
}

static int finds;

static int find_dll(void *user, const char *name, const void **data, size_t *size)
{
    char file[256];
    blob b;
    size_t n = strlen(name);
    (void)user;
    snprintf(file, sizeof file, "%s%s", name, (n > 4 && !strcmp(name + n - 4, ".dll")) ? "" : ".dll");
    if (!read_file(file, &b)) return 0;
    finds++;
    *data = b.data;
    *size = b.size;
    return 1;
}

static void release_dll(void *user, const void *data) { (void)user; free((void *)data); }

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (verbose || level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

/* ---- host imports -------------------------------------------------------- */

typedef struct { b32_process *p; b32_module *dll; int calls; } host_ctx;

/* host_twice(x): computed by calling back into the DLL's t_add(x, x) */
static void host_twice(b32_cpu *c, void *user)
{
    host_ctx *h = (host_ctx *)user;
    uint32_t x = b32_hle_arg(c, 0), args[2], r = 0;
    args[0] = x; args[1] = x;
    h->calls++;
    if (b32_process_call(h->p, b32_module_export(h->dll, "t_add"), B32_CDECL, args, 2, &r, NULL) != B32_EXIT_NONE)
        r = 0xBAD;
    b32_cpu_set_reg(c, B32_EAX, r);
}

static void host_seven(b32_cpu *c, void *user) { (void)user; b32_cpu_set_reg(c, B32_EAX, 7); }
static void get_tick_count(b32_cpu *c, void *user) { (void)user; b32_cpu_set_reg(c, B32_EAX, 4242); }

static b32_process *new_process(host_ctx *h, int with_host)
{
    b32_process_config cfg;
    b32_process *p;
    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    cfg.find_dll = find_dll;
    cfg.release_dll = release_dll;
    p = b32_process_create(&cfg);
    if (!p) return NULL;
    h->p = p; h->dll = NULL; h->calls = 0;
    if (with_host) {
        b32_process_add_import(p, "hostapi.dll", "host_twice", host_twice, h, 0);
        b32_process_add_import_ordinal(p, "hostapi", 7, host_seven, h, 0);
        b32_process_add_import(p, "KERNEL32.dll", "GetTickCount", get_tick_count, NULL, 0);
    }
    return p;
}

static uint32_t rd32(b32_process *p, uint32_t a) { uint32_t v = 0; b32_mem_read(b32_process_mem(p), a, &v, 4); return v; }

static uint32_t call(b32_process *p, b32_module *m, const char *fn, b32_callconv cc, uint32_t a, uint32_t b)
{
    uint32_t args[2], r = 0xFFFFFFFFu, at = b32_module_export(m, fn);
    b32_exit e;
    args[0] = a; args[1] = b;
    CHECK(at != 0);
    if (!at) return r;
    e = b32_process_call(p, at, cc, args, 2, &r, NULL);
    if (e != B32_EXIT_NONE) printf("    call %s: exit %d (%s)\n", fn, (int)e, b32_process_last_error(p));
    CHECK_EQ(e, B32_EXIT_NONE);
    return r;
}

/* ---- tests --------------------------------------------------------------- */

static void check_module(b32_process *p, b32_module *m, int attach_expected)
{
    uint32_t base = b32_module_base(m), s, a;
    char text[32];
    CHECK_EQ(rd32(p, b32_module_export(m, "t_attach_count")), attach_expected);
    CHECK_EQ(rd32(p, b32_module_export(m, "t_tls_callbacks")), attach_expected);
    CHECK_EQ(call(p, m, "t_add", B32_CDECL, 2, 3), 5);
    CHECK_EQ(call(p, m, "t_mul", B32_STDCALL, 6, 7), 42);
    /* string pointer: relocated into this copy of the image */
    s = rd32(p, b32_module_export(m, "t_hello"));
    CHECK(s >= base && s < base + b32_module_size(m));
    memset(text, 0, sizeof text);
    b32_mem_read(b32_process_mem(p), s, text, 18);
    CHECK(!strcmp(text, "hello from testdll"));
    /* ordinal-only export */
    CHECK(b32_module_export(m, "t_by_ordinal") == 0);
    a = b32_module_export_ordinal(m, 42);
    CHECK(a != 0);
    if (a) {
        uint32_t r = 0;
        CHECK_EQ(b32_process_call(p, a, B32_CDECL, NULL, 0, &r, NULL), B32_EXIT_NONE);
        CHECK_EQ(r, 42 + rd32(p, b32_module_export(m, "t_counter")));
    }
}

static void t_load(void)
{
    host_ctx h;
    b32_process *p = new_process(&h, 1);
    b32_module *m = NULL, *m2;
    blob b;
    uint32_t fwd;
    CHECK(p != NULL);
    if (!p) return;
    CHECK(read_file("testdll.dll", &b));
    finds = 0;
    CHECK_EQ(b32_process_load(p, NULL, b.data, b.size, 0, &m), B32_OK);
    free(b.data);
    if (!m) { printf("    %s\n", b32_process_last_error(p)); b32_process_destroy(p); return; }
    h.dll = m;
    CHECK(!strcmp(b32_module_name(m), "testdll.dll"));
    CHECK(b32_module_entry(m) != 0);
    check_module(p, m, 1);

    /* TLS: the template value plus one from the callback */
    CHECK_EQ(call(p, m, "t_tls_value", B32_CDECL, 0, 0), 1235);

    /* host imports: by name (which calls back into the guest), by ordinal,
     * and kernel32 */
    CHECK_EQ(call(p, m, "t_call_host", B32_CDECL, 10, 0), 21);
    CHECK_EQ(h.calls, 1);
    CHECK_EQ(rd32(p, b32_module_export(m, "t_counter")), 1);
    CHECK_EQ(call(p, m, "t_call_ordinal", B32_CDECL, 0, 0), 7);
    CHECK_EQ(call(p, m, "t_tick", B32_CDECL, 0, 0), 4242);

    /* the forwarder loads helperdll through find_dll; helperdll imports
     * t_add back from the already-loaded testdll */
    CHECK(b32_process_find_module(p, "helperdll") == NULL);
    if (b32_module_export(m, "t_no_forwarder")) {
        /* an MSVC build, which can't link the forwarder: load helperdll
         * directly instead */
        printf("    no forwarder in this build: loading helperdll directly\n");
        fwd = 0;
        CHECK(read_file("helperdll.dll", &b));
        CHECK_EQ(b32_process_load(p, NULL, b.data, b.size, 0, &m2), B32_OK);
        free(b.data);
        finds++;
    } else {
        fwd = b32_module_export(m, "t_fwd");
        CHECK(fwd != 0);
    }
    CHECK_EQ(finds, 1);
    m2 = b32_process_find_module(p, "HELPERDLL.DLL");
    CHECK(m2 != NULL);
    if (m2) {
        uint32_t r = 0;
        if (!fwd) fwd = b32_module_export(m2, "t2_plain");
        CHECK_EQ(fwd, b32_module_export(m2, "t2_plain"));
        CHECK_EQ(b32_process_call(p, fwd, B32_CDECL, NULL, 0, &r, NULL), B32_EXIT_NONE);
        CHECK_EQ(r, 77);
        CHECK_EQ(call(p, m2, "t2_add", B32_CDECL, 1, 2), 103);
    }
    CHECK_EQ(finds, 1);
    b32_process_destroy(p);
}

static void t_relocate_and_no_init(void)
{
    host_ctx h;
    b32_process *p = new_process(&h, 1);
    b32_module *m1 = NULL, *m2 = NULL;
    blob b;
    if (!p) { CHECK(0); return; }
    CHECK(read_file("testdll.dll", &b));
    CHECK_EQ(b32_process_load(p, "testdll.dll", b.data, b.size, 0, &m1), B32_OK);
    CHECK_EQ(b32_process_load(p, "testdll_b.dll", b.data, b.size, B32_LOAD_NO_INIT, &m2), B32_OK);
    free(b.data);
    if (!m1 || !m2) { b32_process_destroy(p); return; }
    h.dll = m2;
    CHECK(b32_module_base(m1) != b32_module_base(m2));
    /* not initialised yet: no DllMain, no TLS callback */
    CHECK_EQ(rd32(p, b32_module_export(m2, "t_attach_count")), 0);
    CHECK_EQ(b32_module_init(m2), B32_OK);
    check_module(p, m2, 1);
    CHECK_EQ(call(p, m2, "t_tls_value", B32_CDECL, 0, 0), 1235);
    CHECK_EQ(b32_module_init(m2), B32_OK);     /* only once */
    CHECK_EQ(rd32(p, b32_module_export(m2, "t_attach_count")), 1);
    /* the two copies have separate data */
    CHECK_EQ(call(p, m2, "t_call_host", B32_CDECL, 4, 0), 9);
    CHECK_EQ(rd32(p, b32_module_export(m2, "t_counter")), 1);
    CHECK_EQ(rd32(p, b32_module_export(m1, "t_counter")), 0);
    b32_process_destroy(p);
}

static void t_missing_host(void)
{
    host_ctx h;
    b32_process *p = new_process(&h, 0);
    b32_module *m = NULL;
    blob b;
    uint32_t r = 0, a;
    b32_exit_info info;
    if (!p) { CHECK(0); return; }
    CHECK(read_file("testdll.dll", &b));
    /* loads: the missing imports become stubs */
    CHECK_EQ(b32_process_load(p, NULL, b.data, b.size, 0, &m), B32_OK);
    free(b.data);
    if (!m) { b32_process_destroy(p); return; }
    CHECK_EQ(call(p, m, "t_add", B32_CDECL, 1, 1), 2);
    a = b32_module_export(m, "t_call_host");
    CHECK_EQ(b32_process_call(p, a, B32_CDECL, &r, 1, &r, &info), B32_EXIT_UNIMPLEMENTED);
    CHECK(strstr(b32_process_last_error(p), "host_twice") != NULL);
    a = b32_module_export(m, "t_call_ordinal");
    CHECK_EQ(b32_process_call(p, a, B32_CDECL, NULL, 0, &r, &info), B32_EXIT_UNIMPLEMENTED);
    CHECK(strstr(b32_process_last_error(p), "7") != NULL);
    a = b32_module_export(m, "t_tick");
    CHECK_EQ(b32_process_call(p, a, B32_CDECL, NULL, 0, &r, &info), B32_EXIT_UNIMPLEMENTED);
    CHECK(strstr(b32_process_last_error(p), "GetTickCount") != NULL);
    b32_process_destroy(p);
}

static const b32t_case cases[] = {
    { "dll.load", t_load },
    { "dll.relocate_and_no_init", t_relocate_and_no_init },
    { "dll.missing_host", t_missing_host },
    B32T_END
};

int main(int argc, char **argv)
{
    const b32t_case *t;
    int run = 0, failed = 0, i;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else dll_dir = argv[i];
    }
    if (!dll_dir) dll_dir = getenv("BRIDGE32_TEST_DLL_DIR");
    if (!dll_dir || !*dll_dir) {
        printf("no test DLL directory given: skipped\n");
        return 77;
    }
    for (t = cases; t->name; t++) {
        b32t_failed = 0;
        printf("run  %s\n", t->name);
        t->fn();
        run++;
        if (b32t_failed) { failed++; printf("FAIL %s\n", t->name); }
        else printf("ok   %s\n", t->name);
    }
    printf("%d tests, %d failed, %ld checks\n", run, failed, b32t_checks);
    return failed ? 1 : 0;
}
