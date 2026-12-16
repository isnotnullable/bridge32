/*
 * b32_bench: how much slower the same code runs through bridge32 than
 * natively. The kernels in kernels.c and vec.h are built both as a 32-bit
 * guest DLL (tests/bench/dll) and into this program; zlib and Lua DLLs
 * from the real-world suite can be timed too.
 *
 * Usage: b32_bench BENCH-DLL [--zlib ZLIB-DLL] [--lua LUA-DLL] [--quick] [--soft-fp] [--no-jit]
 *                  [--only TEXT] [--reps N]
 * --only: just the workloads whose name contains TEXT ("integer", "x87", "256 ents", "Lua").
 * --reps: runs per timing (default 3; the best one counts).
 * --soft-fp: the software float core only, as on hosts without x86 SSE/x87.
 * --no-jit: the interpreter only, as on hosts without the JIT.
 * Exits 77 (skipped) when no DLL is given.
 *
 * Every result is the best of several runs. Checksums are compared so a
 * fast wrong answer doesn't count.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "bridge32/bridge32.h"
#include "kernels.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
static double now_s(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}
#else
#include <time.h>
static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}
#endif

#ifdef B32_HAVE_NATIVE_ZLIB
#include <zlib.h>
#endif
#ifdef B32_HAVE_NATIVE_LUA
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#endif

static int quick, soft, nojit, failures, reps = 3;
static const char *only;   /* --only: run the workloads whose name contains this */
static const char *lua_file;   /* --lua-script */
static int want(const char *name) { return !only || strstr(name, only) != NULL; }
static b32_process *P;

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

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (level >= B32_LOG_ERROR) printf("    [%d] %s\n", (int)level, msg);
}

static b32_process *new_process(void)
{
    b32_process_config cfg;
    b32_win32_config wc;
    b32_process *p;
    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    p = b32_process_create(&cfg);
    memset(&wc, 0, sizeof wc);
    wc.root = ".";
    if (!p || b32_process_add_win32(p, &wc) != B32_OK) { printf("cannot create a process\n"); exit(1); }
    return p;
}

static b32_module *load(b32_process *p, const char *path)
{
    size_t size;
    void *img = read_file(path, &size);
    b32_module *m = NULL;
    if (!img) { printf("cannot read %s\n", path); exit(1); }
    if (b32_process_load(p, path, img, size, 0, &m) != B32_OK) {
        printf("cannot load %s: %s\n", path, b32_process_last_error(p));
        exit(1);
    }
    free(img);
    return m;
}

static uint32_t need(b32_module *m, const char *name)
{
    uint32_t a = b32_module_export(m, name);
    if (!a) { printf("missing export %s\n", name); exit(1); }
    return a;
}

static b32_val gcall(b32_process *p, uint32_t fn, const char *sig, const b32_val *a)
{
    b32_val r;
    b32_exit_info info;
    memset(&r, 0, sizeof r);
    if (b32_process_call_sig(p, fn, B32_CDECL, sig, a, &r, &info) != B32_EXIT_NONE) {
        printf("guest call stopped at %08x: %s\n", (unsigned)info.eip, b32_process_last_error(p));
        exit(1);
    }
    return r;
}

static uint64_t guest_insns(b32_process *p)
{
    b32_cpu_stats s;
    b32_cpu_get_stats(b32_process_cpu(p), &s);
    return s.instructions;
}

/* ---- reporting ---------------------------------------------------------------------- */

typedef struct { double native_s, emu_s; uint64_t insns; } timing;

static void report(const char *name, const char *unit, double units, timing t, int same)
{
    printf("%-30s native %9.3f ms   emulated %9.3f ms   x%6.1f   %7.1f M guest insn/s   %s",
           name, t.native_s * 1e3, t.emu_s * 1e3, t.emu_s / t.native_s,
           t.insns / t.emu_s / 1e6, same ? "" : "RESULTS DIFFER");
    if (unit) printf("   (%.3f us per %s emulated)", t.emu_s / units * 1e6, unit);
    printf("\n");
    if (!same) failures++;
}

#define BEST(var, expr) do { int rep_; double t0_, d_; var = 1e30; \
    for (rep_ = 0; rep_ < reps; rep_++) { t0_ = now_s(); expr; d_ = now_s() - t0_; if (d_ < var) var = d_; } } while (0)

/* ---- the kernels ------------------------------------------------------------------- */

static float trace_impl(const float *start, const float *end)
{
    /* the floor is z = 0 */
    if (end[2] >= 0.0f || start[2] <= end[2]) return 1.0f;
    return start[2] / (start[2] - end[2]);
}
static float BK_CALL native_trace(const float *start, const float *end) { return trace_impl(start, end); }
static void guest_trace(b32_process *p, void *user, const b32_val *a, b32_val *r)
{
    float s[3], e[3];
    (void)user;
    b32_mem_read(b32_process_mem(p), a[0].p, s, sizeof s);
    b32_mem_read(b32_process_mem(p), a[1].p, e, sizeof e);
    r->f = trace_impl(s, e);
}

static int BK_CALL native_cb(int a, int b) { return (a ^ b) & 0xFF; }
static void guest_cb(b32_process *p, void *user, const b32_val *a, b32_val *r)
{
    (void)p; (void)user;
    r->i = (a[0].i ^ a[1].i) & 0xFF;
}

static void init_ents(bk_entity *e, int n)
{
    int i;
    memset(e, 0, sizeof *e * (size_t)n);
    for (i = 0; i < n; i++) {
        e[i].origin[0] = (float)((i * 397) % 2048) - 1024.0f;
        e[i].origin[1] = (float)((i * 811) % 2048) - 1024.0f;
        e[i].origin[2] = (float)(i % 5) * 40.0f + 24.0f;
        e[i].velocity[0] = (float)(i % 7) * 30.0f;
        e[i].velocity[1] = (float)(i % 3) * -40.0f;
        e[i].health = i % 9 ? 100 : 0;
    }
}

static void bench_kernels(const char *dll)
{
    b32_module *m = load(P, dll);
    uint32_t f_int = need(m, "bk_int"), f_empty = need(m, "bk_empty"), f_cb = need(m, "bk_callbacks");
    uint32_t f_x87 = need(m, "bk_frame_x87"), f_sse = need(m, "bk_frame_sse");
    uint32_t cb = b32_process_host_callback(P, B32_CDECL, "i(ii)", guest_cb, NULL);
    uint32_t tr = b32_process_host_callback(P, B32_CDECL, "f(pp)", guest_trace, NULL);
    b32_val a[4];
    timing t;
    uint64_t i0;
    unsigned rounds = quick ? 20 : 200, rn = 0, re = 0;
    int calls = quick ? 20000 : 200000, i, sum_n = 0, sum_e = 0;
    static const int counts[] = { 16, 64, 256 };
    unsigned ci;

    /* integer */
    if (want("integer (crc, sort, hash)")) {
        BEST(t.native_s, rn = bk_int(rounds));
        a[0].u = rounds;
        i0 = guest_insns(P);
        BEST(t.emu_s, re = gcall(P, f_int, "u(u)", a).u);
        t.insns = (guest_insns(P) - i0) / (unsigned)reps;
        report("integer (crc, sort, hash)", NULL, 0, t, rn == re);
    }

    /* host-to-guest calls */
    if (want("host-to-guest calls")) {
        BEST(t.native_s, for (i = 0, sum_n = 0; i < calls; i++) sum_n += bk_empty(i));
        i0 = guest_insns(P);
        BEST(t.emu_s, for (i = 0, sum_e = 0; i < calls; i++) { a[0].i = i; sum_e += gcall(P, f_empty, "i(i)", a).i; });
        t.insns = (guest_insns(P) - i0) / (unsigned)reps;
        report("host-to-guest calls", "call", calls, t, sum_n == sum_e);
    }

    /* guest-to-host calls */
    if (want("guest-to-host calls")) {
        BEST(t.native_s, sum_n = bk_callbacks(native_cb, calls));
        a[0].u = cb; a[1].i = calls;
        i0 = guest_insns(P);
        BEST(t.emu_s, sum_e = gcall(P, f_cb, "i(pi)", a).i);
        t.insns = (guest_insns(P) - i0) / (unsigned)reps;
        report("guest-to-host calls", "call", calls, t, sum_n == sum_e);
    }

    /* game-like frames */
    for (ci = 0; ci < sizeof counts / sizeof counts[0]; ci++) {
        int n = counts[ci], frames = quick ? 10 : 100, v;
        bk_entity *ents = (bk_entity *)malloc(sizeof *ents * (size_t)n);
        uint32_t g = b32_process_malloc(P, (uint32_t)(sizeof *ents * (size_t)n));
        for (v = 0; v < 2; v++) {
            char name[64];
            float rn_f = 0, re_f = 0;
            uint32_t fn = v ? f_sse : f_x87;
            snprintf(name, sizeof name, "game frame, %d ents, %s", n, v ? "SSE" : "x87");
            if (!want(name)) continue;
            BEST(t.native_s, { init_ents(ents, n); rn_f = (v ? bk_frame_sse : bk_frame_x87)(ents, n, frames, native_trace); });
            i0 = guest_insns(P);
            BEST(t.emu_s, {
                init_ents(ents, n);
                b32_mem_write(b32_process_mem(P), g, ents, sizeof *ents * (size_t)n);
                a[0].u = g; a[1].i = n; a[2].i = frames; a[3].u = tr;
                re_f = gcall(P, fn, "f(piip)", a).f;
            });
            t.insns = (guest_insns(P) - i0) / (unsigned)reps;
            /* x87 code keeps more precision than the host's SSE */
            report(name, "frame", frames, t, fabs(rn_f - re_f) <= 1e-3 * fabs(rn_f) + 1e-3);
        }
        b32_process_free(P, g);
        free(ents);
    }
}

/* ---- zlib ----------------------------------------------------------------------------- */

static void bench_zlib(const char *dll)
{
    b32_module *m = load(P, dll);
    uint32_t f_c = need(m, "compress2"), f_u = need(m, "uncompress"), n = quick ? (1u << 18) : (1u << 21);
    uint8_t *in = (uint8_t *)malloc(n), *out = (uint8_t *)malloc(n + n / 8 + 1024), *back = (uint8_t *)malloc(n);
    uint32_t gin = b32_process_malloc(P, n), gout = b32_process_malloc(P, n + n / 8 + 1024), gback = b32_process_malloc(P, n);
    uint32_t glen = b32_process_malloc(P, 4), i, seed = 1, clen_e = 0;
    static const char *const words[] = { "the ", "entity ", "origin ", "velocity ", "trace ", "frame ", "server ", "client " };
    b32_val a[5];
    timing t;
    uint64_t i0;
    for (i = 0; i < n;) {
        const char *w;
        seed = seed * 1103515245u + 12345u;
        w = words[(seed >> 16) & 7];
        while (*w && i < n) in[i++] = (uint8_t)*w++;
        if ((seed >> 8) % 11 == 0 && i < n) in[i++] = (uint8_t)('0' + (seed >> 20) % 10);
    }
    b32_mem_write(b32_process_mem(P), gin, in, n);
#ifdef B32_HAVE_NATIVE_ZLIB
    {
        uLongf cl = 0, bl = n;
        BEST(t.native_s, { cl = n + n / 8 + 1024; compress2(out, &cl, in, n, 6); });
        i0 = guest_insns(P);
        BEST(t.emu_s, {
            uint32_t l = n + n / 8 + 1024;
            b32_mem_write(b32_process_mem(P), glen, &l, 4);
            a[0].u = gout; a[1].u = glen; a[2].u = gin; a[3].u = n; a[4].i = 6;
            gcall(P, f_c, "i(pppui)", a);
        });
        t.insns = (guest_insns(P) - i0) / (unsigned)reps;
        b32_mem_read(b32_process_mem(P), glen, &clen_e, 4);
        report("zlib compress (level 6)", "MB", n / 1048576.0, t, clen_e == cl);
        BEST(t.native_s, { bl = n; uncompress(back, &bl, out, cl); });
        i0 = guest_insns(P);
        BEST(t.emu_s, {
            b32_mem_write(b32_process_mem(P), glen, &n, 4);
            a[0].u = gback; a[1].u = glen; a[2].u = gout; a[3].u = clen_e;
            gcall(P, f_u, "i(pppu)", a);
        });
        t.insns = (guest_insns(P) - i0) / (unsigned)reps;
        b32_mem_read(b32_process_mem(P), gback, back, n);
        report("zlib uncompress", "MB", n / 1048576.0, t, bl == n && !memcmp(back, in, n));
    }
#else
    (void)f_u; (void)gback; (void)back; (void)out; (void)clen_e; (void)a; (void)i0; (void)t;
    printf("zlib: no native build linked in (BRIDGE32_ZLIB_SOURCE): skipped\n");
#endif
    free(in); free(out); free(back);
}

/* ---- Lua ------------------------------------------------------------------------------- */

static const char lua_script[] =
    "local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end\n"
    "local t = {} for i = 1, 20000 do t[i] = string.format('%05d:%s', (i * 7919) % 20011, tostring(i / 3)) end\n"
    "table.sort(t)\n"
    "local s = 0 for i = 1, #t, 97 do s = s + #t[i] end\n"
    "local v = 0.0 for i = 1, 200000 do v = v + math.sqrt(i) * 0.5 end\n"
    "return tostring(fib(N)) .. ' ' .. s .. ' ' .. string.format('%.3f', v)\n";

/* --lua-script FILE: run this script in place of the built-in one, to time
 * one part of it (tests/bench/lua_parts). */
static const char *lua_file_script(const char *path)
{
    static char buf[8192];
    FILE *f = fopen(path, "rb");
    size_t n;
    if (!f) { printf("cannot read %s\n", path); exit(1); }
    n = fread(buf, 1, sizeof buf - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

static void bench_lua(const char *dll)
{
    b32_module *m = load(P, dll);
    uint32_t f_new = need(m, "luaL_newstate"), f_libs = need(m, "luaL_openlibs"), f_load = need(m, "luaL_loadstring");
    uint32_t f_pcall = need(m, "lua_pcallk"), f_tostr = need(m, "lua_tolstring"), f_settop = need(m, "lua_settop");
    char src[8300], got[128] = "", want[128] = "";
    uint32_t L, gsrc;
    b32_val a[6];
    timing t;
    uint64_t i0;
    if (lua_file) snprintf(src, sizeof src, "%s", lua_file_script(lua_file));
    else snprintf(src, sizeof src, "local N = %d\n%s", quick ? 20 : 25, lua_script);
    L = gcall(P, f_new, "p()", NULL).u;
    a[0].u = L;
    gcall(P, f_libs, "v(p)", a);
    gsrc = b32_process_strdup(P, src);
#ifdef B32_HAVE_NATIVE_LUA
    {
        lua_State *nl = luaL_newstate();
        luaL_openlibs(nl);
        BEST(t.native_s, {
            luaL_loadstring(nl, src);
            lua_pcall(nl, 0, 1, 0);
            snprintf(want, sizeof want, "%s", lua_tostring(nl, -1));
            lua_settop(nl, 0);
        });
        lua_close(nl);
    }
#else
    t.native_s = 0;
#endif
    i0 = guest_insns(P);
    BEST(t.emu_s, {
        uint32_t s;
        a[0].u = L; a[1].u = gsrc;
        gcall(P, f_load, "i(pp)", a);
        a[0].u = L; a[1].i = 0; a[2].i = 1; a[3].i = 0; a[4].u = 0; a[5].u = 0;
        gcall(P, f_pcall, "i(piiiip)", a);
        a[0].u = L; a[1].i = -1; a[2].u = 0;
        s = gcall(P, f_tostr, "p(pip)", a).u;
        snprintf(got, sizeof got, "%s", s ? b32_process_str(P, s) : "?");
        a[0].u = L; a[1].i = 0;
        gcall(P, f_settop, "v(pi)", a);
    });
    t.insns = (guest_insns(P) - i0) / (unsigned)reps;
#ifdef B32_HAVE_NATIVE_LUA
    report("Lua (fib, strings, sort, math)", NULL, 0, t, !strcmp(got, want));
#else
    printf("Lua emulated %.3f ms (%s); no native build linked in\n", t.emu_s * 1e3, got);
#endif
}

int main(int argc, char **argv)
{
    const char *zlib = NULL, *lua = NULL;
    int i;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2 || !*argv[1]) { printf("no benchmark DLL given: skipped\n"); return 77; }
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--zlib") && i + 1 < argc) zlib = argv[++i];
        else if (!strcmp(argv[i], "--lua") && i + 1 < argc) lua = argv[++i];
        else if (!strcmp(argv[i], "--lua-script") && i + 1 < argc) lua_file = argv[++i];
        else if (!strcmp(argv[i], "--quick")) quick = 1;
        else if (!strcmp(argv[i], "--soft-fp")) soft = 1;
        else if (!strcmp(argv[i], "--no-jit")) nojit = 1;
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) reps = atoi(argv[++i]);
    }
    if (quick) reps = 1;
    if (reps < 1) reps = 1;
    P = new_process();
    if (soft) b32_cpu_set_soft_fp(b32_process_cpu(P), 1);
    printf("JIT: %s\n", b32_cpu_set_jit(b32_process_cpu(P), !nojit) ? "on" : "off");
    bench_kernels(argv[1]);
    if (zlib && *zlib && want("zlib")) bench_zlib(zlib);
    if (lua && *lua && want("Lua")) bench_lua(lua);
    b32_process_destroy(P);
    if (failures) printf("%d benchmarks gave different results\n", failures);
    return failures ? 1 : 0;
}
