/*
 * b32_rctest: the 1.0 release-candidate suite through bridge32. Each DLL
 * from tests/realworld/rc (SQLite, libjpeg-turbo, libpng, Vorbis, LAME,
 * ODE, Box2D, FreeType, OpenSSL's libcrypto, each built from its own
 * sources with a small driver) is loaded into a fresh process with the
 * built-in kernel32 and C runtime, and its transcript (rc_test) is
 * compared with the one the same DLL file wrote when loaded natively by a
 * 32-bit Windows process (rc_native32.c, --save).
 *
 * Usage: b32_rctest [options] DLL[@INPUT] ...
 *   DLL@INPUT     hand INPUT's bytes to the DLL first (rc_input), e.g. the font
 *   --expect DIR  compare each transcript with DIR/NAME.txt (from rc_native32 --save)
 *   --save DIR    write the transcripts to DIR/NAME.txt
 *   --bench       time the workloads too, best of --reps (default 3)
 *   --native DIR  with --bench: DIR/times.txt from rc_native32 --bench, for the ratios
 *   --quick       small workloads
 *   --root DIR    the guest's file directory (default: the current one)
 *   --only TEXT   just the DLLs whose name contains TEXT
 *   -v            print the transcripts
 * Exits 77 (skipped) when no DLL is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "bridge32/bridge32.h"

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

#define OUT_CAP (1 << 20)

static int verbose, bench, quick, reps = 3;
static const char *expect_dir, *save_dir, *native_dir, *root = ".", *only;

static void *read_file(const char *path, size_t *n)
{
    FILE *f = fopen(path, "rb");
    long len;
    void *b;
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    fseek(f, 0, SEEK_SET);
    b = malloc(len > 0 ? (size_t)len + 1 : 1);
    if (!b || fread(b, 1, (size_t)len, f) != (size_t)len) { fclose(f); free(b); return NULL; }
    fclose(f);
    ((char *)b)[len] = 0;
    *n = (size_t)len;
    return b;
}

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

/* the DLL's name without directories and extension: rc_sqlite */
static void base_name(const char *path, char *out, size_t cap)
{
    const char *b = path, *p;
    size_t n;
    for (p = path; *p; p++) if (*p == '/' || *p == '\\') b = p + 1;
    n = strcspn(b, ".@");
    if (n >= cap) n = cap - 1;
    memcpy(out, b, n);
    out[n] = 0;
}

typedef struct { b32_process *p; b32_module *m; int failed; } guest;

static b32_val V(uint32_t u) { b32_val v; memset(&v, 0, sizeof v); v.u = u; return v; }

static uint32_t gcall(guest *g, const char *fn, const char *sig, const b32_val *a)
{
    b32_val r;
    b32_exit_info info;
    uint32_t addr = b32_module_export(g->m, fn);
    memset(&r, 0, sizeof r);
    if (g->failed) return 0;
    if (!addr) { printf("  missing export %s\n", fn); g->failed = 1; return 0; }
    if (b32_process_call_sig(g->p, addr, B32_CDECL, sig, a, &r, &info) != B32_EXIT_NONE) {
        printf("  %s stopped: exit %d at %08x: %s\n", fn, (int)info.reason, (unsigned)info.eip, b32_process_last_error(g->p));
        g->failed = 1;
        return 0;
    }
    return r.u;
}

/* the native run's timings: lines of "name<TAB>ms<TAB>checksum" */
typedef struct { char name[96]; double ms; unsigned sum; } native_time;
static native_time ntimes[64];
static int nntimes;

static void read_native_times(void)
{
    char path[1024], line[256];
    FILE *f;
    snprintf(path, sizeof path, "%s/times.txt", native_dir);
    f = fopen(path, "r");
    if (!f) { printf("cannot read %s\n", path); return; }
    while (nntimes < 64 && fgets(line, sizeof line, f)) {
        char *t1 = strchr(line, '\t'), *t2;
        if (!t1) continue;
        *t1 = 0;
        t2 = strchr(t1 + 1, '\t');
        if (!t2) continue;
        snprintf(ntimes[nntimes].name, sizeof ntimes[nntimes].name, "%.95s", line);
        ntimes[nntimes].ms = atof(t1 + 1);
        ntimes[nntimes].sum = (unsigned)strtoul(t2 + 1, NULL, 16);
        nntimes++;
    }
    fclose(f);
}

static int run_dll(const char *arg)
{
    char path[1024], name[128], file[1200];
    const char *at = strchr(arg, '@');
    b32_process_config cfg;
    b32_win32_config wc;
    guest g;
    void *img;
    size_t size, n;
    uint32_t buf;
    int len, rc = 0, i, nb;
    b32_val a[2];
    char *out;

    snprintf(path, sizeof path, "%.*s", at ? (int)(at - arg) : (int)strlen(arg), arg);
    base_name(path, name, sizeof name);
    if (only && !strstr(name, only)) return 0;
    img = read_file(path, &size);
    if (!img) { printf("%s: cannot read %s\n", name, path); return 1; }
    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    memset(&g, 0, sizeof g);
    g.p = b32_process_create(&cfg);
    memset(&wc, 0, sizeof wc);
    wc.root = root;
    if (!g.p || b32_process_add_win32(g.p, &wc) != B32_OK) { printf("cannot create a process\n"); return 1; }
    if (b32_process_load(g.p, path, img, size, 0, &g.m) != B32_OK) {
        printf("%s: load failed: %s\n", name, b32_process_last_error(g.p));
        b32_process_destroy(g.p);
        free(img);
        return 1;
    }
    free(img);

    if (at) {
        void *in = read_file(at + 1, &n);
        uint32_t gin;
        if (!in) { printf("%s: cannot read %s\n", name, at + 1); b32_process_destroy(g.p); return 1; }
        gin = b32_process_malloc(g.p, (uint32_t)n);
        b32_mem_write(b32_process_mem(g.p), gin, in, n);
        a[0] = V(gin); a[1] = V((uint32_t)n);
        gcall(&g, "rc_input", "v(pi)", a);
        free(in);
    }

    /* the transcript */
    buf = b32_process_malloc(g.p, OUT_CAP);
    a[0] = V(buf); a[1] = V(OUT_CAP);
    {
        double t0 = now_s();
        len = (int)gcall(&g, "rc_test", "i(pi)", a);
        out = (char *)malloc(OUT_CAP + 1);
        if (len < 0 || len > OUT_CAP) len = 0;
        b32_mem_read(b32_process_mem(g.p), buf, out, (size_t)len);
        out[len] = 0;
        if (g.failed) rc = 1;
        else if (!len) { printf("%s: no transcript\n", name); rc = 1; }
        if (verbose || g.failed) printf("--- %s (emulated):\n%s---\n", name, out);
        if (save_dir) {
            FILE *f;
            snprintf(file, sizeof file, "%s/%s.txt", save_dir, name);
            f = fopen(file, "wb");
            if (f) { fwrite(out, 1, (size_t)len, f); fclose(f); }
        }
        if (!rc && expect_dir) {
            char *want;
            size_t wn;
            snprintf(file, sizeof file, "%s/%s.txt", expect_dir, name);
            want = (char *)read_file(file, &wn);
            if (!want) { printf("%s: cannot read %s\n", name, file); rc = 1; }
            else if (wn != (size_t)len || memcmp(want, out, wn)) {
                /* the first line that differs */
                const char *x = out, *y = want;
                int line = 1;
                while (*x && *x == *y) { if (*x == '\n') line++; x++; y++; }
                while (x > out && x[-1] != '\n') { x--; y--; }
                printf("%s: DIFFERS from the native run at line %d\n  emulated: %.*s\n  native:   %.*s\n", name, line,
                       (int)strcspn(x, "\n"), x, (int)strcspn(y, "\n"), y);
                rc = 1;
            }
            free(want);
        }
        if (!rc) {
            int lines = 0;
            const char *c;
            for (c = out; *c; c++) lines += *c == '\n';
            printf("%-12s %s (%d lines, %.0f ms)\n", name, expect_dir ? "same as the native run" : "ran", lines, (now_s() - t0) * 1e3);
        }
        free(out);
    }

    if (bench && !g.failed) {
        nb = (int)gcall(&g, "rc_bench_count", "i()", NULL);
        for (i = 0; i < nb && !g.failed; i++) {
            char bname[96];
            uint32_t s;
            unsigned sum = 0;
            double best = 1e30, t0, d, minsn;
            b32_cpu_stats st0, st1;
            int r, k;
            a[0] = V((uint32_t)i);
            s = gcall(&g, "rc_bench_name", "p(i)", a);
            snprintf(bname, sizeof bname, "%s", s ? b32_process_str(g.p, s) : "?");
            b32_cpu_get_stats(b32_process_cpu(g.p), &st0);
            for (r = 0; r < (quick ? 1 : reps); r++) {
                a[0] = V((uint32_t)i); a[1] = V((uint32_t)quick);
                t0 = now_s();
                sum = gcall(&g, "rc_bench", "u(ii)", a);
                d = now_s() - t0;
                if (d < best) best = d;
            }
            if (g.failed) break;
            b32_cpu_get_stats(b32_process_cpu(g.p), &st1);
            minsn = (double)(st1.instructions - st0.instructions) / (quick ? 1 : reps) / 1e6;
            for (k = 0; k < nntimes; k++) if (!strcmp(ntimes[k].name, bname)) break;
            if (k < nntimes) {
                int same = ntimes[k].sum == sum;
                printf("%-34s native32 %9.3f ms   emulated %9.3f ms   x%5.2f   %7.0f M insns  %s\n", bname, ntimes[k].ms, best * 1e3,
                       best * 1e3 / ntimes[k].ms, minsn, same ? "" : "CHECKSUMS DIFFER");
                if (!same) rc = 1;
            } else {
                printf("%-34s emulated %9.3f ms   %7.0f M insns   (checksum %08x)\n", bname, best * 1e3, minsn, sum);
            }
        }
        if (g.failed) rc = 1;
    }
    b32_process_destroy(g.p);
    if (rc) printf("%s: FAILED\n", name);
    return rc;
}

int main(int argc, char **argv)
{
    int i, failed = 0, ran = 0;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--expect") && i + 1 < argc) expect_dir = argv[++i];
        else if (!strcmp(argv[i], "--save") && i + 1 < argc) save_dir = argv[++i];
        else if (!strcmp(argv[i], "--native") && i + 1 < argc) native_dir = argv[++i];
        else if (!strcmp(argv[i], "--root") && i + 1 < argc) root = argv[++i];
        else if (!strcmp(argv[i], "--only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) reps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bench")) bench = 1;
        else if (!strcmp(argv[i], "--quick")) quick = 1;
        else if (!strcmp(argv[i], "-v")) verbose = 1;
    }
    if (reps < 1) reps = 1;
    if (native_dir) read_native_times();
    for (i = 1; i < argc; i++) {
        if (argv[i][0] == '-') {
            if (strcmp(argv[i], "--bench") && strcmp(argv[i], "--quick") && strcmp(argv[i], "-v")) i++;
            continue;
        }
        if (!*argv[i]) continue;
        failed += run_dll(argv[i]);
        ran++;
    }
    if (!ran) { printf("no DLL given: skipped\n"); return 77; }
    printf("%d of %d DLLs %s\n", ran - failed, ran, failed ? "passed" : "passed: ok");
    return failed ? 1 : 0;
}
