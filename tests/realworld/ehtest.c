/*
 * Real-world exception check: a 32-bit DLL built by MSVC with the static
 * CRT (tests/realworld/eh) that uses __try/__except, __finally and C++
 * try/catch. The CRT's own frame handlers run in the guest; bridge32
 * supplies the dispatch, RaiseException and RtlUnwind.
 *
 * Usage: b32_ehtest EH-DLL
 * Exits 77 (skipped) when no DLL is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "bridge32/bridge32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

static void *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    long len;
    void *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(len > 0 ? (size_t)len : 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); return NULL; }
    fclose(f);
    *n = (size_t)len;
    return b;
}

static int32_t call(b32_process *p, b32_module *m, const char *name, const char *sig, const b32_val *a)
{
    b32_val r;
    b32_exit_info info;
    uint32_t fn = b32_module_export(m, name);
    r.i = 0;
    if (!fn) { printf("%s: not exported\n", name); failures++; return 0; }
    if (b32_process_call_sig(p, fn, B32_CDECL, sig, a, &r, &info) != B32_EXIT_NONE) {
        printf("%s: stopped (exit %d at %08x): %s\n", name, (int)info.reason, (unsigned)info.eip, b32_process_last_error(p));
        failures++;
        return 0;
    }
    return r.i;
}

static void expect(const char *what, int32_t got, int32_t want)
{
    printf("%-28s %d%s\n", what, (int)got, got == want ? "" : "  WRONG");
    if (got != want) { printf("    expected %d\n", (int)want); failures++; }
}

int main(int argc, char **argv)
{
    b32_process_config cfg;
    b32_win32_config wc;
    b32_process *p;
    b32_module *m;
    b32_val a[2];
    void *img;
    size_t size;
    uint32_t log;
    int32_t got[4];

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2 || !*argv[1]) { printf("no exception test DLL given: skipped\n"); return 77; }
    img = read_file(argv[1], &size);
    if (!img) { printf("cannot read %s\n", argv[1]); return 1; }

    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    p = b32_process_create(&cfg);
    memset(&wc, 0, sizeof wc);
    if (!p || b32_process_add_win32(p, &wc) != B32_OK) { printf("cannot create a process\n"); return 1; }
    if (b32_process_load(p, "ehtest.dll", img, size, 0, &m) != B32_OK) {
        printf("load failed: %s\n", b32_process_last_error(p));
        return 1;
    }
    free(img);

    expect("seh_av", call(p, m, "seh_av", "i()", NULL), 1);
    a[0].i = 10; a[1].i = 0;
    expect("seh_div(10, 0)", call(p, m, "seh_div", "i(ii)", a), -1);
    a[1].i = 3;
    expect("seh_div(10, 3)", call(p, m, "seh_div", "i(ii)", a), 3);
    log = b32_process_calloc(p, 16);
    a[0].u = log;
    expect("seh_nested", call(p, m, "seh_nested", "i(p)", a), 77);
    b32_mem_read(b32_process_mem(p), log, got, sizeof got);
    expect("  inner filter ran 1st", got[0], 1);
    expect("  outer filter ran 2nd", got[1], 2);
    expect("  __finally (abnormal) 3rd", got[2], 3);
    expect("  __except body 4th", got[3], 4);
    expect("seh_continue", call(p, m, "seh_continue", "i()", NULL), 5);
    a[0].i = 0;
    expect("cxx_throw(0)", call(p, m, "cxx_throw", "i(i)", a), 41);
    a[0].i = 5;
    expect("cxx_throw(5)", call(p, m, "cxx_throw", "i(i)", a), 46);
    expect("cxx_rethrow", call(p, m, "cxx_rethrow", "i()", NULL), 3);
    /* and the DLL still works after all that */
    expect("seh_av again", call(p, m, "seh_av", "i()", NULL), 1);

    b32_process_destroy(p);
    printf("%s: %s\n", argv[1], failures ? "FAILED" : "ok");
    return failures ? 1 : 0;
}
