/*
 * C++ exceptions in a guest DLL (MSVC, static CRT, /EHsc).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
struct Guard {
    int *count;
    explicit Guard(int *c) : count(c) {}
    ~Guard() { ++*count; }
};

struct Failure {
    int code;
};

static void deep(int depth, int *count)
{
    Guard g(count);
    if (depth == 0) throw Failure{ 40 };
    deep(depth - 1, count);
}

/* throws through depth+1 frames with destructors: code + destructors run */
extern "C" __declspec(dllexport) int __cdecl cxx_throw(int depth)
{
    int count = 0;
    try {
        deep(depth, &count);
    } catch (const Failure &f) {
        return f.code + count;
    }
    return -1;
}

/* catch by type, then catch (...) of a rethrow: 3 */
extern "C" __declspec(dllexport) int __cdecl cxx_rethrow(void)
{
    int r = 0;
    try {
        try {
            throw 7;
        } catch (int v) {
            r = v == 7 ? 1 : 0;
            throw;
        }
    } catch (...) {
        r += 2;
    }
    return r;
}
