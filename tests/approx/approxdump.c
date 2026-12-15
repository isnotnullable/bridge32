/*
 * Records the host CPU's rcpss and rsqrtss results, the two SSE
 * approximations whose exact values differ between CPU vendors.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Prints the CPU name, how many leading significand bits the results
 * depend on, and with -dump the tables themselves (one hex line each), in
 * the form src/cpu/approx.c keeps them. x86 hosts only.
 */
#include <emmintrin.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#ifdef _MSC_VER
#include <intrin.h>
#else
#include <cpuid.h>
#endif

static uint32_t rcp(uint32_t x)
{
    __m128 v = _mm_castsi128_ps(_mm_cvtsi32_si128((int)x));
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(_mm_rcp_ss(v)));
}

static uint32_t rsq(uint32_t x)
{
    __m128 v = _mm_castsi128_ps(_mm_cvtsi32_si128((int)x));
    return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(_mm_rsqrt_ss(v)));
}

static void cpu_name(char out[49])
{
    unsigned r[12], i;
    for (i = 0; i < 3; i++) {
#ifdef _MSC_VER
        int t[4];
        __cpuid(t, (int)(0x80000002u + i));
        memcpy(&r[4 * i], t, 16);
#else
        __get_cpuid(0x80000002u + i, &r[4 * i], &r[4 * i + 1], &r[4 * i + 2], &r[4 * i + 3]);
#endif
    }
    memcpy(out, r, 48);
    out[48] = 0;
}

/* The fewest leading significand bits the results for exponent field e
 * depend on. */
static int depends(uint32_t (*f)(uint32_t), uint32_t e)
{
    int k;
    for (k = 8; k < 23; k++) {
        uint32_t m, low = (1u << (23 - k)) - 1;
        int ok = 1;
        for (m = 0; m < (1u << 23) && ok; m++)
            if (f(e << 23 | m) != f(e << 23 | (m & ~low))) ok = 0;
        if (ok) return k;
    }
    return 23;
}

static void dump(const char *name, uint32_t (*f)(uint32_t), uint32_t e, int k)
{
    uint32_t i;
    printf("%s e=%u k=%d:", name, e, k);
    for (i = 0; i < (1u << k); i++) printf(" %08x", f(e << 23 | i << (23 - k)));
    printf("\n");
}

int main(int argc, char **argv)
{
    char name[49];
    int kr, ks0, ks1, k;
    cpu_name(name);
    kr = depends(rcp, 127);
    ks0 = depends(rsq, 127);
    ks1 = depends(rsq, 128);
    k = ks0 > ks1 ? ks0 : ks1;
    printf("cpu: %s\nrcp depends on %d bits, rsqrt on %d\n", name, kr, k);
    if (argc > 1 && !strcmp(argv[1], "-dump")) {
        dump("rcp", rcp, 127, kr);
        dump("rsqrt", rsq, 127, k);
        dump("rsqrt", rsq, 128, k);
    }
    return 0;
}
