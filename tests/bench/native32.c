/*
 * b32_bench_native32: the benchmark kernels as native 32-bit code, with the
 * guest DLL's compiler flags. It gives the second baseline in README.md and
 * PERFORMANCE.md: what the same x87 or SSE2 code costs on the real CPU,
 * before any emulation. Not part of the main CMake build (the library
 * needs a 64-bit host). tests/bench/native32/CMakeLists.txt builds it in a
 * 32-bit configure of its own, as CI does; or by hand, on Linux with
 * gcc-multilib:
 *
 *   cd tests/bench
 *   gcc -m32 -O2 -march=pentium3 -c kernels.c
 *   gcc -m32 -O2 -march=pentium3 -mfpmath=387 -c vec_x87.c
 *   gcc -m32 -O2 -march=pentium3 -msse2 -mfpmath=sse -c vec_sse.c
 *   gcc -m32 -O2 -march=pentium3 native32.c kernels.o vec_x87.o vec_sse.o -lm -o b32_bench_native32
 *
 * Counts and entity set-up match bench.c. Each figure is the best of three.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#define _POSIX_C_SOURCE 200809L
#include "kernels.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static double now_s(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + ts.tv_nsec * 1e-9;
}

static float trace(const float *start, const float *end)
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

int main(void)
{
    static const int counts[] = { 16, 64, 256 };
    volatile unsigned ru = 0;
    volatile float rf = 0;
    double best, t0, d;
    int r, c, v;

    for (best = 1e30, r = 0; r < 3; r++) { t0 = now_s(); ru = bk_int(200); d = now_s() - t0; if (d < best) best = d; }
    printf("integer (crc, sort, hash)      %9.3f ms\n", best * 1e3);
    for (c = 0; c < 3; c++) {
        int n = counts[c], frames = 100;
        bk_entity *ents = (bk_entity *)malloc(sizeof *ents * (size_t)n);
        for (v = 0; v < 2; v++) {
            for (best = 1e30, r = 0; r < 3; r++) {
                t0 = now_s();
                init_ents(ents, n);
                rf = (v ? bk_frame_sse : bk_frame_x87)(ents, n, frames, trace);
                d = now_s() - t0;
                if (d < best) best = d;
            }
            printf("game frame, %3d ents, %s      %9.3f us per frame\n", n, v ? "SSE" : "x87", best / frames * 1e6);
        }
        free(ents);
    }
    (void)ru; (void)rf;
    return 0;
}
