/*
 * Real-world DLL check: Lua, built unmodified from its own sources as a
 * 32-bit DLL (tests/realworld/lua), run through bridge32 with its built-in
 * kernel32 and C runtime. The same scripts run against a native build of
 * the same sources when one is linked in (BRIDGE32_LUA_SOURCE), and the
 * results must match. Lua's errors are longjmp (or, in MSVC builds,
 * longjmp with SEH unwinding) across its own C frames, so this also checks
 * those paths.
 *
 * Usage: b32_luatest LUA-DLL [-v]
 * Exits 77 (skipped) when no DLL is given.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "bridge32/bridge32.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef B32_HAVE_NATIVE_LUA
#include "lua.h"
#include "lauxlib.h"
#include "lualib.h"
#endif

/* Each script returns one string. They avoid what legitimately differs
 * between hosts: pairs() order, memory sizes, clocks, inf/nan spellings
 * and the last bit of libm results. */
static const char *const scripts[] = {
    /* arithmetic, integers and floats */
    "local t = {}\n"
    "for i = 1, 20 do t[#t+1] = string.format('%d:%d:%.6f', i * i * i, (i * 7919) % 13, i / 7) end\n"
    "t[#t+1] = tostring(2^53) .. ' ' .. tostring(math.maxinteger) .. ' ' .. tostring(math.mininteger)\n"
    "t[#t+1] = tostring(7 // 2) .. ' ' .. tostring(-7 // 2) .. ' ' .. tostring(7 % -3) .. ' ' .. tostring(-7.5 % 2)\n"
    "t[#t+1] = tostring(math.maxinteger + 1 == math.mininteger) .. ' ' .. tostring(1e15) .. ' ' .. tostring(0.1 + 0.2)\n"
    "t[#t+1] = string.format('%.10g %.10g %.10g %.10g', math.sqrt(2), math.sin(1), math.exp(1), math.log(10))\n"
    "t[#t+1] = string.format('%5.2f|%-8s|%x|%X|%o|%e|%g', 3.14159, 'ab', 255, 48879, 8, 12345.678, 0.0001)\n"
    "t[#t+1] = tostring(tonumber('0x1p4')) .. ' ' .. tostring(tonumber('  12  ')) .. ' ' .. tostring(tonumber('1e2'))\n"
    "t[#t+1] = tostring(math.tointeger(3.0)) .. ' ' .. tostring(math.floor(-3.5)) .. ' ' .. tostring(math.ceil(-3.5))\n"
    "return table.concat(t, '\\n')\n",

    /* strings and patterns */
    "local s = 'The quick brown fox jumps over the lazy dog'\n"
    "local t = {}\n"
    "t[#t+1] = s:upper() .. '|' .. s:lower() .. '|' .. s:reverse() .. '|' .. #s\n"
    "t[#t+1] = (s:gsub('%w+', function(w) return w:sub(1,1):upper() .. w:sub(2) end))\n"
    "t[#t+1] = tostring(s:find('fox')) .. ' ' .. tostring(s:find('o', 15, true)) .. ' ' .. tostring(s:match('(%a+) dog'))\n"
    "local words = {} for w in s:gmatch('%a+') do words[#words+1] = w end\n"
    "table.sort(words, function(a, b) return a:lower() < b:lower() end)\n"
    "t[#t+1] = table.concat(words, ',')\n"
    "t[#t+1] = string.rep('ab', 5, '-') .. ' ' .. string.format('%q', 'a\\nb\"c\\0d')\n"
    "t[#t+1] = table.concat({string.byte('Lua!', 1, -1)}, ' ') .. ' ' .. string.char(72, 105)\n"
    "t[#t+1] = (('x = 1, y = 22, z = 333'):gsub('(%w+) = (%w+)', '%2=%1'))\n"
    "t[#t+1] = string.format('%s %s', ('  trim  '):match('^%s*(.-)%s*$'), ('a,b,,c'):gsub(',', ';'))\n"
    "local packed = string.pack('<i4 i8 d z', -2, 1 << 40, 1.5, 'hi')\n"
    "local a, b, c, d = string.unpack('<i4 i8 d z', packed)\n"
    "t[#t+1] = #packed .. ' ' .. a .. ' ' .. b .. ' ' .. c .. ' ' .. d\n"
    "t[#t+1] = utf8.char(72, 228, 8364, 128512) .. ' ' .. utf8.len('h\\u{E4}\\u{20AC}')\n"
    "return table.concat(t, '\\n')\n",

    /* tables, closures, metatables, coroutines */
    "local t = {}\n"
    "local list = {} for i = 1, 200 do list[i] = (i * 7919) % 1009 end\n"
    "table.sort(list) t[#t+1] = list[1] .. ' ' .. list[100] .. ' ' .. list[200]\n"
    "table.sort(list, function(a, b) return a > b end) t[#t+1] = list[1] .. ' ' .. list[200]\n"
    "table.insert(list, 1, -1) table.remove(list, 3) t[#t+1] = #list .. ' ' .. list[1] .. ' ' .. list[3]\n"
    "t[#t+1] = table.concat(table.move({1,2,3,4,5}, 2, 4, 1, {}), ',') .. ' ' .. select('#', table.unpack({1, nil, 3}, 1, 3))\n"
    "local function counter() local n = 0 return function() n = n + 1 return n end end\n"
    "local c1, c2 = counter(), counter() c1() c1() t[#t+1] = c1() .. ' ' .. c2()\n"
    "local V = {} V.__index = V\n"
    "V.__add = function(a, b) return setmetatable({x = a.x + b.x, y = a.y + b.y}, V) end\n"
    "V.__tostring = function(v) return '(' .. v.x .. ',' .. v.y .. ')' end\n"
    "V.__eq = function(a, b) return a.x == b.x and a.y == b.y end\n"
    "local p = setmetatable({x = 1, y = 2}, V) + setmetatable({x = 10, y = 20}, V)\n"
    "t[#t+1] = tostring(p) .. ' ' .. tostring(p == setmetatable({x = 11, y = 22}, V))\n"
    "local gen = coroutine.wrap(function() for i = 1, 5 do coroutine.yield(i * i) end return 'done' end)\n"
    "local out = {} for i = 1, 6 do out[#out+1] = tostring(gen()) end t[#t+1] = table.concat(out, ',')\n"
    "local co = coroutine.create(function(a, b) local c = coroutine.yield(a + b) error('inside ' .. c) end)\n"
    "local ok1, v1 = coroutine.resume(co, 2, 3) local ok2, v2 = coroutine.resume(co, 'co')\n"
    "t[#t+1] = tostring(ok1) .. ' ' .. v1 .. ' ' .. tostring(ok2) .. ' ' .. v2 .. ' ' .. coroutine.status(co)\n"
    "local keys = {} for k in pairs({alpha = 1, beta = 2, gamma = 3, [1] = 'x'}) do keys[#keys+1] = tostring(k) end\n"
    "table.sort(keys) t[#t+1] = table.concat(keys, ',')\n"
    "local big = {} for i = 1, 20000 do big[i] = {i, tostring(i)} end\n"
    "local sum = 0 for i = 1, #big, 7 do sum = sum + big[i][1] + #big[i][2] end\n"
    "big = nil collectgarbage() collectgarbage() t[#t+1] = tostring(sum)\n"
    "return table.concat(t, '\\n')\n",

    /* errors: error, pcall, xpcall, runtime errors, deep recursion */
    "local t = {}\n"
    "t[#t+1] = tostring(select(2, pcall(error, 'plain')))\n"
    "t[#t+1] = tostring(select(2, pcall(error, {code = 42})).code)\n"
    "t[#t+1] = select(2, pcall(function() local x = nil return x.y end))\n"
    "t[#t+1] = select(2, pcall(function() return 1 + {} end))\n"
    "t[#t+1] = select(2, pcall(function() return #5 end))\n"
    "t[#t+1] = select(2, pcall(string.rep))\n"
    "t[#t+1] = select(2, xpcall(function() error('deep', 2) end, function(m) return 'handled: ' .. m end))\n"
    "local function rec(n) if n == 0 then error('bottom') end return rec(n - 1) end\n"
    "t[#t+1] = select(2, pcall(rec, 150))\n"
    "local function inf(n) return 1 + inf(n + 1) end\n"
    "local ok, m = pcall(inf, 1) t[#t+1] = tostring(ok) .. ' ' .. tostring(m):gsub('^.-:%d+: ', '')\n"
    "t[#t+1] = select(2, load('return +'))\n"
    "t[#t+1] = tostring(load('return 2 * 21')())\n"
    "local n = 0 for i = 1, 300 do if not pcall(error, i) then n = n + 1 end end t[#t+1] = tostring(n)\n"
    "return table.concat(t, '\\n')\n",
};
#define NSCRIPTS (sizeof scripts / sizeof scripts[0])

/* ---- through bridge32 -------------------------------------------------------------- */

typedef struct {
    b32_process *p;
    b32_module *m;
    uint32_t L, f_newstate, f_openlibs, f_loadstring, f_pcallk, f_tolstring, f_settop, f_close;
    int failed;
} emu;

static b32_val V(uint32_t u) { b32_val v; memset(&v, 0, sizeof v); v.u = u; return v; }

static uint32_t call(emu *e, uint32_t fn, const char *sig, const b32_val *args)
{
    b32_val r;
    b32_exit_info info;
    r.u = 0;
    if (e->failed) return 0;
    if (b32_process_call_sig(e->p, fn, B32_CDECL, sig, args, &r, &info) != B32_EXIT_NONE) {
        printf("guest call stopped: exit %d at %08x: %s\n", (int)info.reason, (unsigned)info.eip, b32_process_last_error(e->p));
        e->failed = 1;
        return 0;
    }
    return r.u;
}

static char *e_run(emu *e, const char *src)
{
    b32_val a[6];
    uint32_t s = b32_process_strdup(e->p, src), lenp = b32_process_malloc(e->p, 4), str, len = 0;
    int rc;
    char *out;
    a[0] = V(e->L); a[1] = V(s);
    rc = (int)call(e, e->f_loadstring, "i(pp)", a);
    if (rc == 0) {
        a[0] = V(e->L); a[1] = V(0); a[2] = V(1); a[3] = V(0); a[4] = V(0); a[5] = V(0);
        rc = (int)call(e, e->f_pcallk, "i(piiiip)", a);
    }
    a[0] = V(e->L); a[1] = V((uint32_t)-1); a[2] = V(lenp);
    str = call(e, e->f_tolstring, "p(pip)", a);
    b32_mem_read(b32_process_mem(e->p), lenp, &len, 4);
    if (!str) len = 0;
    out = (char *)malloc(len + 32);
    {
        size_t at = (size_t)snprintf(out, 32, "rc %d\n", rc);
        if (len) b32_mem_read(b32_process_mem(e->p), str, out + at, len);
        out[at + len] = 0;
    }
    a[0] = V(e->L); a[1] = V(0);
    call(e, e->f_settop, "v(pi)", a);
    b32_process_free(e->p, s);
    b32_process_free(e->p, lenp);
    return out;
}

#ifdef B32_HAVE_NATIVE_LUA
static char *n_run(lua_State *L, const char *src)
{
    int rc = luaL_loadstring(L, src);
    size_t len = 0;
    const char *s;
    char *out;
    if (rc == 0) rc = lua_pcall(L, 0, 1, 0);
    s = lua_tolstring(L, -1, &len);
    out = (char *)malloc(len + 32);
    snprintf(out, 32, "rc %d\n", rc);
    if (s) { size_t at = strlen(out); memcpy(out + at, s, len); out[at + len] = 0; }
    lua_settop(L, 0);
    return out;
}
#endif

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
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

static uint32_t need(emu *e, const char *name)
{
    uint32_t a = b32_module_export(e->m, name);
    if (!a) { printf("the DLL does not export %s\n", name); e->failed = 1; }
    return a;
}

int main(int argc, char **argv)
{
    b32_process_config cfg;
    b32_win32_config wc;
    emu e;
    void *img;
    size_t size, i;
    int verbose = argc > 2 && !strcmp(argv[2], "-v"), rc = 0;
    b32_val a[1];

    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc < 2 || !*argv[1]) { printf("no Lua DLL given: skipped\n"); return 77; }
    img = read_file(argv[1], &size);
    if (!img) { printf("cannot read %s\n", argv[1]); return 1; }

    memset(&cfg, 0, sizeof cfg);
    cfg.log = logger;
    memset(&e, 0, sizeof e);
    e.p = b32_process_create(&cfg);
    memset(&wc, 0, sizeof wc);
    if (!e.p || b32_process_add_win32(e.p, &wc) != B32_OK) { printf("cannot create a process\n"); return 1; }
    if (b32_process_load(e.p, "lua54.dll", img, size, 0, &e.m) != B32_OK) {
        printf("load failed: %s\n", b32_process_last_error(e.p));
        return 1;
    }
    free(img);
    e.f_newstate = need(&e, "luaL_newstate");
    e.f_openlibs = need(&e, "luaL_openlibs");
    e.f_loadstring = need(&e, "luaL_loadstring");
    e.f_pcallk = need(&e, "lua_pcallk");
    e.f_tolstring = need(&e, "lua_tolstring");
    e.f_settop = need(&e, "lua_settop");
    e.f_close = need(&e, "lua_close");
    if (e.failed) return 1;
    e.L = call(&e, e.f_newstate, "p()", NULL);
    a[0] = V(e.L);
    call(&e, e.f_openlibs, "v(p)", a);
    if (!e.L || e.failed) { printf("luaL_newstate failed\n"); return 1; }

    {
#ifdef B32_HAVE_NATIVE_LUA
        lua_State *L = luaL_newstate();
        luaL_openlibs(L);
#endif
        for (i = 0; i < NSCRIPTS; i++) {
            char *got = e_run(&e, scripts[i]);
            if (verbose || e.failed) printf("script %u (emulated):\n%s\n", (unsigned)i, got);
            if (e.failed) { rc = 1; free(got); break; }
#ifdef B32_HAVE_NATIVE_LUA
            {
                char *want = n_run(L, scripts[i]);
                if (strcmp(got, want)) {
                    printf("script %u differs\n--- emulated:\n%s\n--- native:\n%s\n", (unsigned)i, got, want);
                    rc = 1;
                } else {
                    printf("script %u: same (%u bytes)\n", (unsigned)i, (unsigned)strlen(got));
                }
                free(want);
            }
#else
            printf("script %u: %s\n", (unsigned)i, strncmp(got, "rc 0\n", 5) ? "FAILED" : "ran");
            if (strncmp(got, "rc 0\n", 5)) { printf("%s\n", got); rc = 1; }
#endif
            free(got);
        }
#ifdef B32_HAVE_NATIVE_LUA
        lua_close(L);
#else
        printf("no native Lua linked in: checked that the emulated scripts run\n");
#endif
    }
    a[0] = V(e.L);
    call(&e, e.f_close, "v(p)", a);
    if (e.failed) rc = 1;
    b32_process_destroy(e.p);
    printf("%s: %s\n", argv[1], rc ? "FAILED" : "ok");
    return rc;
}
