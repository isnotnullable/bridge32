/*
 * rcpss / rsqrtss: the SSE approximations whose exact results differ
 * between CPU vendors.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * B32_FPMODEL_HOST uses the host's own instruction on x86 hosts, so a guest
 * sees what native code on the same machine sees (Intel results elsewhere).
 * B32_FPMODEL_INTEL and B32_FPMODEL_AMD give one vendor's results on any
 * host, from tables recorded on real CPUs with tests/approx/approxdump.c.
 * Neither instruction depends on MXCSR.
 */
#include "../b32_internal.h"
#include "approx_tables.h"

#if defined(__SSE2__) || defined(_M_X64) || (defined(_M_IX86_FP) && _M_IX86_FP >= 2)
#include <emmintrin.h>
#define HOST_X86 1
#endif

static unsigned entry(const char *tab, uint32_t i)
{
    unsigned v = 0, k;
    for (k = 0; k < 3; k++) {
        char ch = tab[3 * i + k];
        v = v << 4 | (unsigned)(ch <= '9' ? ch - '0' : ch - 'A' + 10);
    }
    return v;
}

static uint32_t table(int model, int rsqrt, uint32_t x)
{
    uint32_t sg = x & 0x80000000u, e = (x >> 23) & 0xFF, m = x & 0x7FFFFFu;
    int amd = model == B32_FPMODEL_AMD;
    if (e == 0xFF && m) return x | 0x400000u;              /* NaN: quieted */
    if (e == 0) return sg | 0x7F800000u;                   /* zero or denormal: infinity */
    if (rsqrt && sg) return 0xFFC00000u;                   /* negative: default NaN */
    if (e == 0xFF) return sg;                              /* infinity: zero */
    if (!rsqrt) {
        int k = amd ? APPROX_AMD_RCP_K : APPROX_INTEL_RCP_K;
        int32_t re = 253 - (int32_t)e;
        unsigned t = entry(amd ? approx_amd_rcp : approx_intel_rcp, m >> (23 - k));
        if (re <= 0) return sg;                            /* below the normal range: flushed */
        return sg | (uint32_t)re << 23 | (uint32_t)t << 11;
    } else {
        int k = amd ? APPROX_AMD_RSQRT_K : APPROX_INTEL_RSQRT_K;
        int32_t ue = (int32_t)e - 127, odd = ue & 1;
        int32_t re = 126 - (ue - odd) / 2;
        const char *tab = odd ? (amd ? approx_amd_rsqrt_odd : approx_intel_rsqrt_odd)
                              : (amd ? approx_amd_rsqrt_even : approx_intel_rsqrt_even);
        return (uint32_t)re << 23 | (uint32_t)entry(tab, m >> (23 - k)) << 11;
    }
}

uint32_t b32_approx(int model, int rsqrt, uint32_t x)
{
#ifdef HOST_X86
    if (model == B32_FPMODEL_HOST) {
        __m128 v = _mm_castsi128_ps(_mm_cvtsi32_si128((int)x));
        v = rsqrt ? _mm_rsqrt_ss(v) : _mm_rcp_ss(v);
        return (uint32_t)_mm_cvtsi128_si32(_mm_castps_si128(v));
    }
#endif
    return table(model, rsqrt, x);
}

void b32_cpu_set_fp_model(b32_cpu *cpu, b32_fp_model model)
{
    if (model == B32_FPMODEL_HOST || model == B32_FPMODEL_INTEL || model == B32_FPMODEL_AMD)
        cpu->fp_model = (uint8_t)model;
}

b32_fp_model b32_cpu_get_fp_model(const b32_cpu *cpu) { return (b32_fp_model)cpu->fp_model; }

int b32_cpu_set_soft_fp(b32_cpu *cpu, int soft)
{
    if (cpu->soft_fp != (uint8_t)(soft != 0)) cpu->flush_req = 1;   /* the JIT built it in */
    cpu->soft_fp = (uint8_t)(soft != 0);
#if B32_HOST_SSE
    return 1;
#else
    return 0;
#endif
}
