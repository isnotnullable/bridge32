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
 * With Lua's sources the Lua benchmark is timed as well. Build them as
 * 32-bit code with the flags the guest DLL gets (CMake's Release mode):
 *
 *   gcc -m32 -O3 -DNDEBUG -c $(ls LUA/l*.c | grep -v -E '/(lua|luac|ltests|onelua)\.c$')
 *   gcc -m32 -O2 -march=pentium3 -DB32_HAVE_NATIVE_LUA -ILUA native32.c *.o -lm -o b32_bench_native32
 *
 * Counts, entity set-up, the Lua script and the workload names match
 * bench.c, and tools/perf_history.py pairs the two outputs by name. Each
 * figure is the total time of the best of three runs.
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

#ifdef B32_HAVE_NATIVE_LUA
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"

/* the same script as in bench.c */
static const char lua_script[] =
    "local N = 25\n"
    "local function fib(n) if n < 2 then return n end return fib(n - 1) + fib(n - 2) end\n"
    "local t = {} for i = 1, 20000 do t[i] = string.format('%05d:%s', (i * 7919) % 20011, tostring(i / 3)) end\n"
    "table.sort(t)\n"
    "local s = 0 for i = 1, #t, 97 do s = s + #t[i] end\n"
    "local v = 0.0 for i = 1, 200000 do v = v + math.sqrt(i) * 0.5 end\n"
    "return tostring(fib(N)) .. ' ' .. s .. ' ' .. string.format('%.3f', v)\n";
#endif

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

#ifdef B32_HAVE_NATIVE_LUA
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
#endif

int main(int argc, char **argv)
{
#ifdef B32_HAVE_NATIVE_LUA
    const char *script = lua_script;
#endif
    (void)argc; (void)argv;
    static const int counts[] = { 16, 64, 256 };
    volatile unsigned ru = 0;
    volatile float rf = 0;
    double best, t0, d;
    char name[64];
    int r, c, v;

    for (best = 1e30, r = 0; r < 3; r++) { t0 = now_s(); ru = bk_int(200); d = now_s() - t0; if (d < best) best = d; }
    printf("%-30s native32 %9.3f ms\n", "integer (crc, sort, hash)", best * 1e3);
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
            snprintf(name, sizeof name, "game frame, %d ents, %s", n, v ? "SSE" : "x87");
            printf("%-30s native32 %9.3f ms   (%.3f us per frame)\n", name, best * 1e3, best / frames * 1e6);
        }
        free(ents);
    }
#ifdef B32_HAVE_NATIVE_LUA
    if (argc == 3 && !strcmp(argv[1], "--lua-script")) script = lua_file_script(argv[2]);
    {
        lua_State *L = luaL_newstate();
        luaL_openlibs(L);
        for (best = 1e30, r = 0; r < 3; r++) {
            t0 = now_s();
            luaL_loadstring(L, script);
            lua_pcall(L, 0, 1, 0);
            snprintf(name, sizeof name, "%s", lua_tostring(L, -1));
            lua_settop(L, 0);
            d = now_s() - t0;
            if (d < best) best = d;
        }
        lua_close(L);
        printf("%-30s native32 %9.3f ms   (%s)\n", "Lua (fib, strings, sort, math)", best * 1e3, name);
    }
#endif
    (void)ru; (void)rf;
    return 0;
}
