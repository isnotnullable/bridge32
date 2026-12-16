/*
 * b32_rc_native32: the release-candidate suite's DLLs (tests/realworld/rc)
 * loaded natively by a 32-bit Windows process, with LoadLibrary, on the
 * real CPU. It writes the transcripts b32_rctest compares against, and
 * times the same workloads for the ratios.
 *
 * Built in a 32-bit configure of its own (tests/realworld/rc_native32),
 * as CI does, or by hand: cl /O2 rc_native32.c, or i686-w64-mingw32-gcc.
 *
 * Usage: b32_rc_native32 [--save DIR] [--bench] [--reps N] [--quick] DLL[@INPUT] ...
 *   --save DIR  write the transcripts to DIR/NAME.txt, and with --bench
 *               the timings to DIR/times.txt
 *
 * Libraries that choose code by CPUID are held to what bridge32's CPUID
 * offers (SSE2), so both runs take the same paths and give the same
 * results: OPENSSL_ia32cap for OpenSSL, JSIMD_FORCESSE2 for
 * libjpeg-turbo (Box2D's driver sets its solver width itself).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define OUT_CAP (1 << 20)

typedef void (__cdecl *input_fn)(const void *, int);
typedef int (__cdecl *test_fn)(char *, int);
typedef int (__cdecl *count_fn)(void);
typedef const char *(__cdecl *name_fn)(int);
typedef unsigned (__cdecl *bench_fn)(int, int);

static double now_s(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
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

int main(int argc, char **argv)
{
    const char *save = NULL;
    int bench = 0, quick = 0, reps = 3, i, failed = 0, ran = 0;
    FILE *times = NULL;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (sizeof(void *) != 4) { printf("build this as a 32-bit program: it loads 32-bit DLLs\n"); return 1; }
    /* bridge32's CPUID: FPU, TSC, CX8, CMOV, MMX, FXSR, SSE, SSE2 */
    SetEnvironmentVariableA("OPENSSL_ia32cap", "0x07808111:0");
    SetEnvironmentVariableA("JSIMD_FORCESSE2", "1");
    _putenv("OPENSSL_ia32cap=0x07808111:0");
    _putenv("JSIMD_FORCESSE2=1");
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--save") && i + 1 < argc) save = argv[++i];
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) reps = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--bench")) bench = 1;
        else if (!strcmp(argv[i], "--quick")) quick = 1;
    }
    if (reps < 1 || quick) reps = 1;
    if (save && bench) {
        char p[1024];
        snprintf(p, sizeof p, "%s/times.txt", save);
        times = fopen(p, "w");
    }
    for (i = 1; i < argc; i++) {
        char path[1024], name[128];
        const char *at;
        HMODULE m;
        test_fn t;
        char *out;
        int len;
        if (argv[i][0] == '-') {
            if (!strcmp(argv[i], "--save") || !strcmp(argv[i], "--reps")) i++;
            continue;
        }
        at = strchr(argv[i], '@');
        snprintf(path, sizeof path, "%.*s", at ? (int)(at - argv[i]) : (int)strlen(argv[i]), argv[i]);
        base_name(path, name, sizeof name);
        ran++;
        m = LoadLibraryA(path);
        if (!m) { printf("%s: cannot load %s (error %lu)\n", name, path, (unsigned long)GetLastError()); failed++; continue; }
        if (at) {
            input_fn in = (input_fn)(void *)GetProcAddress(m, "rc_input");
            size_t n;
            void *data = read_file(at + 1, &n);
            if (!in || !data) { printf("%s: cannot hand it %s\n", name, at + 1); failed++; continue; }
            in(data, (int)n);
            free(data);
        }
        t = (test_fn)(void *)GetProcAddress(m, "rc_test");
        out = (char *)malloc(OUT_CAP + 1);
        {
            double t0 = now_s();
            len = t ? t(out, OUT_CAP) : -1;
            if (len < 0) { printf("%s: rc_test failed\n", name); failed++; len = 0; }
            out[len] = 0;
            printf("%-12s native (%.0f ms)\n", name, (now_s() - t0) * 1e3);
        }
        if (save) {
            char p[1200];
            FILE *f;
            snprintf(p, sizeof p, "%s/%s.txt", save, name);
            f = fopen(p, "wb");
            if (f) { fwrite(out, 1, (size_t)len, f); fclose(f); }
        }
        free(out);
        if (bench) {
            count_fn cnt = (count_fn)(void *)GetProcAddress(m, "rc_bench_count");
            name_fn nm = (name_fn)(void *)GetProcAddress(m, "rc_bench_name");
            bench_fn b = (bench_fn)(void *)GetProcAddress(m, "rc_bench");
            int k, nb = cnt ? cnt() : 0;
            for (k = 0; k < nb; k++) {
                double best = 1e30, t0, d;
                unsigned sum = 0;
                int r;
                for (r = 0; r < reps; r++) {
                    t0 = now_s();
                    sum = b(k, quick);
                    d = now_s() - t0;
                    if (d < best) best = d;
                }
                printf("%-34s native32 %9.3f ms   (checksum %08x)\n", nm(k), best * 1e3, sum);
                if (times) fprintf(times, "%s\t%.4f\t%08x\n", nm(k), best * 1e3, sum);
            }
        }
    }
    if (times) fclose(times);
    printf("%d of %d DLLs ran\n", ran - failed, ran);
    return failed ? 1 : 0;
}
