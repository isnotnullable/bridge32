/*
 * b32_bench32: the benchmark kernels as native 32-bit code, with the guest
 * DLL's compiler flags. b32_bench's "native" column is a 64-bit build of
 * the kernels; this is the second baseline, the same 32-bit x87 or SSE2
 * code on the real CPU, which is what an emulator can at best match.
 *
 * Usage: b32_bench32 [--quick] [--reps N]
 * Prints one line per workload, named as in b32_bench.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef _WIN32
#define _POSIX_C_SOURCE 200809L
#endif
#include "kernels.h"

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

static int reps = 3;

#define BEST(var, expr) do { int rep_; double t0_, d_; var = 1e30; \
    for (rep_ = 0; rep_ < reps; rep_++) { t0_ = now_s(); expr; d_ = now_s() - t0_; if (d_ < var) var = d_; } } while (0)

/* as in bench.c */
static float BK_CALL trace(const float *start, const float *end)
{
    if (end[2] >= 0.0f || start[2] <= end[2]) return 1.0f;
    return start[2] / (start[2] - end[2]);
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

int main(int argc, char **argv)
{
    static const int counts[] = { 16, 64, 256 };
    int quick = 0, i;
    unsigned ci, r = 0;
    double t;
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--quick")) quick = 1;
        else if (!strcmp(argv[i], "--reps") && i + 1 < argc) reps = atoi(argv[++i]);
    }
    if (quick || reps < 1) reps = 1;
    BEST(t, r = bk_int(quick ? 20 : 200));
    printf("%-30s native32 %9.3f ms   (%08x)\n", "integer (crc, sort, hash)", t * 1e3, r);
    for (ci = 0; ci < sizeof counts / sizeof counts[0]; ci++) {
        int n = counts[ci], frames = quick ? 10 : 100, v;
        bk_entity *ents = (bk_entity *)malloc(sizeof *ents * (size_t)n);
        for (v = 0; v < 2; v++) {
            char name[64];
            float res = 0;
            BEST(t, { init_ents(ents, n); res = (v ? bk_frame_sse : bk_frame_x87)(ents, n, frames, trace); });
            snprintf(name, sizeof name, "game frame, %d ents, %s", n, v ? "SSE" : "x87");
            printf("%-30s native32 %9.3f ms   (%.3f)\n", name, t * 1e3, (double)res);
        }
        free(ents);
    }
    return 0;
}
