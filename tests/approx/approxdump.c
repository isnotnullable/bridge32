/*
 * Records the host CPU's rcpss and rsqrtss results, the two SSE
 * approximations whose exact values differ between CPU vendors.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Prints the CPU name and how many leading significand bits the results
 * depend on. -dump also prints the tables (one hex line each), the input
 * of tools/mkapprox.py. -check compares bridge32's model for the host's
 * vendor with the host on every one of the 2^32 inputs. x86 hosts only.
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

/* src/cpu/approx.c */
uint32_t b32_approx(int model, int rsqrt, uint32_t x);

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

static void cpuid(unsigned leaf, unsigned r[4])
{
#ifdef _MSC_VER
    int t[4];
    __cpuid(t, (int)leaf);
    memcpy(r, t, 16);
#else
    __get_cpuid(leaf, &r[0], &r[1], &r[2], &r[3]);
#endif
}

/* 1 Intel, 2 AMD (b32_fp_model values), 0 other */
static int vendor(void)
{
    unsigned r[4] = { 0, 0, 0, 0 };
    char v[13];
    cpuid(0, r);
    memcpy(v, &r[1], 4);
    memcpy(v + 4, &r[3], 4);
    memcpy(v + 8, &r[2], 4);
    v[12] = 0;
    return !strcmp(v, "GenuineIntel") ? 1 : !strcmp(v, "AuthenticAMD") ? 2 : 0;
}

/* Every input: returns the number of mismatches, printing the first few. */
static long check(int model)
{
    long bad = 0;
    uint32_t x = 0;
    do {
        uint32_t h = rcp(x), b = b32_approx(model, 0, x);
        if (h != b && bad++ < 8) printf("  rcp(%08x): cpu %08x bridge32 %08x\n", x, h, b);
        h = rsq(x); b = b32_approx(model, 1, x);
        if (h != b && bad++ < 8) printf("  rsqrt(%08x): cpu %08x bridge32 %08x\n", x, h, b);
    } while (++x != 0);
    return bad;
}

static void cpu_name(char out[49])
{
    unsigned r[12] = { 0 }, i;
    for (i = 0; i < 3; i++) cpuid(0x80000002u + i, &r[4 * i]);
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
    if (argc > 1 && !strcmp(argv[1], "-check")) {
        int v = vendor();
        long bad;
        if (!v) { printf("not an Intel or AMD CPU: nothing to check\n"); return 0; }
        bad = check(v);
        printf("%s model: %ld mismatches over all inputs\n", v == 1 ? "Intel" : "AMD", bad);
        return bad ? 1 : 0;
    }
    return 0;
}
