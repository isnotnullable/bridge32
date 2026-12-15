/*
 * Benchmark kernels: built both as a 32-bit guest DLL (tests/bench/dll)
 * and natively into b32_bench, so the same C runs both ways. Each kernel
 * returns a checksum, so the two runs can be checked against each other
 * and the compiler can't drop the work.
 *
 * The vector code mimics game code of the Quake 2 era: three-float vectors,
 * dot products, square roots and normalisation, with a call into the host
 * (a "trace") every few entities. Built for the guest with x87 code
 * (vec_x87.c) and with SSE (vec_sse.c) from vec.h.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "kernels.h"

/* integer work: a table-free CRC-32, a small sort and some hashing */
BK_EXPORT unsigned BK_CALL bk_int(unsigned rounds)
{
    static unsigned char buf[4096];
    unsigned arr[256], h = 2166136261u, crc = 0xFFFFFFFFu, r, i, j;
    for (i = 0; i < sizeof buf; i++) buf[i] = (unsigned char)(i * 7 + (i >> 5));
    for (r = 0; r < rounds; r++) {
        for (i = 0; i < sizeof buf; i++) {
            crc ^= buf[i];
            for (j = 0; j < 8; j++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
        for (i = 0; i < 256; i++) arr[i] = (i * 2654435761u + r) >> 7;
        for (i = 1; i < 256; i++) {          /* insertion sort */
            unsigned v = arr[i];
            j = i;
            while (j > 0 && arr[j - 1] > v) { arr[j] = arr[j - 1]; j--; }
            arr[j] = v;
        }
        for (i = 0; i < 256; i++) h = (h ^ arr[i]) * 16777619u;
    }
    return crc ^ h;
}

/* nothing: the cost of a host-to-guest call */
BK_EXPORT int BK_CALL bk_empty(int x) { return x + 1; }

/* calls back into the host n times: the cost of a guest-to-host call */
BK_EXPORT int BK_CALL bk_callbacks(int (BK_CALL *fn)(int, int), int n)
{
    int i, s = 0;
    for (i = 0; i < n; i++) s += fn(i, s);
    return s;
}
