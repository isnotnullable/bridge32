/*
 * b32_bench_native32_dll: the benchmark's guest DLLs loaded natively by a
 * 32-bit Windows process. This is the baseline bridge32 is measured
 * against on Windows: the very DLL files b32_bench runs through the
 * emulator, here loaded with LoadLibrary and run on the real CPU.
 * (native32.c is the same idea for hosts that cannot load a DLL: it
 * compiles the kernels' source as 32-bit code instead.)
 *
 * Not part of the main CMake build (the library needs a 64-bit host).
 * tests/bench/native32_dll/CMakeLists.txt builds it in a 32-bit configure
 * of its own, as CI does; or by hand, with MinGW i686 or MSVC x86:
 *
 *   gcc -O2 native32_dll.c -o b32_bench_native32_dll.exe
 *   cl /O2 native32_dll.c /Fe:b32_bench_native32_dll.exe
 *
 * Usage: b32_bench_native32_dll BENCH-DLL [--zlib ZLIB-DLL] [--lua LUA-DLL]
 *
 * Counts, entity set-up, the zlib input, the Lua script and the workload
 * names match bench.c, and tools/perf_history.py pairs the two outputs by
 * name. Each figure is the total time of the best of three runs.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct { float origin[3], velocity[3], mins[3], maxs[3], angles[3]; int flags, health; } bk_entity;
typedef float (__cdecl *bk_trace_fn)(const float *start, const float *end);
typedef unsigned (__cdecl *bk_int_fn)(unsigned rounds);
typedef float (__cdecl *bk_frame_fn)(bk_entity *ents, int n, int frames, bk_trace_fn trace);

/* the same script as in bench.c */
static const char lua_script[] =
    "local N = 25\n"
    "local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end\n"
    "local t = {} for i = 1, 20000 do t[i] = string.format('%05d:%s', (i * 7919) % 20011, tostring(i / 3)) end\n"
    "table.sort(t)\n"
    "local s = 0 for i = 1, #t, 97 do s = s + #t[i] end\n"
    "local v = 0.0 for i = 1, 200000 do v = v + math.sqrt(i) * 0.5 end\n"
    "return tostring(fib(N)) .. ' ' .. s .. ' ' .. string.format('%.3f', v)\n";

static double now_s(void)
{
    LARGE_INTEGER f, c;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&c);
    return (double)c.QuadPart / (double)f.QuadPart;
}

static float __cdecl trace(const float *start, const float *end)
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

static HMODULE load(const char *path)
{
    HMODULE m = LoadLibraryA(path);
    if (!m) { printf("cannot load %s (error %lu)\n", path, (unsigned long)GetLastError()); exit(1); }
    return m;
}

static FARPROC need(HMODULE m, const char *name)
{
    FARPROC p = GetProcAddress(m, name);
    if (!p) { printf("missing export %s\n", name); exit(1); }
    return p;
}

static void bench_kernels(const char *dll)
{
    static const int counts[] = { 16, 64, 256 };
    HMODULE m = load(dll);
    bk_int_fn f_int = (bk_int_fn)(void *)need(m, "bk_int");
    bk_frame_fn f_x87 = (bk_frame_fn)(void *)need(m, "bk_frame_x87"), f_sse = (bk_frame_fn)(void *)need(m, "bk_frame_sse");
    volatile unsigned ru = 0;
    volatile float rf = 0;
    double best, t0, d;
    char name[64];
    int r, c, v;

    for (best = 1e30, r = 0; r < 3; r++) { t0 = now_s(); ru = f_int(200); d = now_s() - t0; if (d < best) best = d; }
    printf("%-30s native32 %9.3f ms\n", "integer (crc, sort, hash)", best * 1e3);
    for (c = 0; c < 3; c++) {
        int n = counts[c], frames = 100;
        bk_entity *ents = (bk_entity *)malloc(sizeof *ents * (size_t)n);
        for (v = 0; v < 2; v++) {
            for (best = 1e30, r = 0; r < 3; r++) {
                t0 = now_s();
                init_ents(ents, n);
                rf = (v ? f_sse : f_x87)(ents, n, frames, trace);
                d = now_s() - t0;
                if (d < best) best = d;
            }
            snprintf(name, sizeof name, "game frame, %d ents, %s", n, v ? "SSE" : "x87");
            printf("%-30s native32 %9.3f ms   (%.3f us per frame)\n", name, best * 1e3, best / frames * 1e6);
        }
        free(ents);
    }
    (void)ru; (void)rf;
}

static void bench_zlib(const char *dll)
{
    typedef int (__cdecl *compress2_fn)(unsigned char *, unsigned long *, const unsigned char *, unsigned long, int);
    typedef int (__cdecl *uncompress_fn)(unsigned char *, unsigned long *, const unsigned char *, unsigned long);
    static const char *const words[] = { "the ", "entity ", "origin ", "velocity ", "trace ", "frame ", "server ", "client " };
    HMODULE m = load(dll);
    compress2_fn f_c = (compress2_fn)(void *)need(m, "compress2");
    uncompress_fn f_u = (uncompress_fn)(void *)need(m, "uncompress");
    unsigned n = 1u << 21, i, seed = 1;
    unsigned char *in = (unsigned char *)malloc(n), *out = (unsigned char *)malloc(n + n / 8 + 1024), *back = (unsigned char *)malloc(n);
    unsigned long cl = 0, bl = 0;
    double best, t0, d;
    int r;
    for (i = 0; i < n;) {
        const char *w;
        seed = seed * 1103515245u + 12345u;
        w = words[(seed >> 16) & 7];
        while (*w && i < n) in[i++] = (unsigned char)*w++;
        if ((seed >> 8) % 11 == 0 && i < n) in[i++] = (unsigned char)('0' + (seed >> 20) % 10);
    }
    for (best = 1e30, r = 0; r < 3; r++) { t0 = now_s(); cl = n + n / 8 + 1024; f_c(out, &cl, in, n, 6); d = now_s() - t0; if (d < best) best = d; }
    printf("%-30s native32 %9.3f ms   (%lu bytes)\n", "zlib compress (level 6)", best * 1e3, cl);
    for (best = 1e30, r = 0; r < 3; r++) { t0 = now_s(); bl = n; f_u(back, &bl, out, cl); d = now_s() - t0; if (d < best) best = d; }
    printf("%-30s native32 %9.3f ms   (%s)\n", "zlib uncompress", best * 1e3, bl == n && !memcmp(back, in, n) ? "round trip ok" : "ROUND TRIP FAILED");
    free(in); free(out); free(back);
}

static const char *lua_use = NULL;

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
    typedef void *(__cdecl *newstate_fn)(void);
    typedef void (__cdecl *state_fn)(void *);
    typedef int (__cdecl *loadstring_fn)(void *, const char *);
    typedef int (__cdecl *pcallk_fn)(void *, int, int, int, int, void *);
    typedef const char *(__cdecl *tolstring_fn)(void *, int, size_t *);
    typedef void (__cdecl *settop_fn)(void *, int);
    HMODULE m = load(dll);
    newstate_fn f_new = (newstate_fn)(void *)need(m, "luaL_newstate");
    state_fn f_libs = (state_fn)(void *)need(m, "luaL_openlibs"), f_close = (state_fn)(void *)need(m, "lua_close");
    loadstring_fn f_load = (loadstring_fn)(void *)need(m, "luaL_loadstring");
    pcallk_fn f_pcall = (pcallk_fn)(void *)need(m, "lua_pcallk");
    tolstring_fn f_tostr = (tolstring_fn)(void *)need(m, "lua_tolstring");
    settop_fn f_settop = (settop_fn)(void *)need(m, "lua_settop");
    void *L = f_new();
    char got[128] = "";
    double best, t0, d;
    int r;
    f_libs(L);
    for (best = 1e30, r = 0; r < 3; r++) {
        const char *s;
        t0 = now_s();
        f_load(L, lua_use ? lua_use : lua_script);
        f_pcall(L, 0, 1, 0, 0, NULL);
        s = f_tostr(L, -1, NULL);
        snprintf(got, sizeof got, "%s", s ? s : "?");
        f_settop(L, 0);
        d = now_s() - t0;
        if (d < best) best = d;
    }
    f_close(L);
    printf("%-30s native32 %9.3f ms   (%s)\n", "Lua (fib, strings, sort, math)", best * 1e3, got);
}

int main(int argc, char **argv)
{
    const char *zlib = NULL, *lua = NULL;
    int i;
    setvbuf(stdout, NULL, _IONBF, 0);
    if (sizeof(void *) != 4) { printf("build this as a 32-bit program: it loads 32-bit DLLs\n"); return 1; }
    if (argc < 2) { printf("usage: %s BENCH-DLL [--zlib ZLIB-DLL] [--lua LUA-DLL] [--lua-script FILE]\n", argv[0]); return 1; }
    for (i = 2; i < argc; i++) {
        if (!strcmp(argv[i], "--zlib") && i + 1 < argc) zlib = argv[++i];
        else if (!strcmp(argv[i], "--lua") && i + 1 < argc) lua = argv[++i];
        else if (!strcmp(argv[i], "--lua-script") && i + 1 < argc) lua_use = lua_file_script(argv[++i]);
    }
    bench_kernels(argv[1]);
    if (zlib) bench_zlib(zlib);
    if (lua) bench_lua(lua);
    return 0;
}
