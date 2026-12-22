/*
 * The built-in Win32 layer: file access through the sandbox and msvcrt's
 * text mode, sscanf and sprintf, the clocks a host supplies, the floating
 * point control word, setjmp/longjmp, heaps and module lookup.
 *
 * Every function is called the way a DLL would call it: through the
 * address its import resolves to.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"
#include "b32_internal.h"
#include "loader/process.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    b32_process *p;
    char out[512];
    size_t out_len;
    int out_stream;
} ctx;

static void on_output(void *user, int stream, const char *text, size_t len)
{
    ctx *x = (ctx *)user;
    if (x->out_len + len >= sizeof x->out) len = sizeof x->out - 1 - x->out_len;
    memcpy(x->out + x->out_len, text, len);
    x->out_len += len;
    x->out[x->out_len] = 0;
    x->out_stream = stream;
}

/* 2023-11-14 22:13:20 UTC */
static uint64_t fixed_now(void *user) { (void)user; return 1700000000ull * 1000000u; }
static uint64_t fixed_ticks(void *user) { (void)user; return 123456789ull; }

static int setup(ctx *x)
{
    b32_win32_config cfg;
    memset(x, 0, sizeof *x);
    x->p = b32_process_create(NULL);
    if (!x->p) return 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.root = ".";
    cfg.command_line = "game.exe +set x 1";
    cfg.output = on_output;
    cfg.now_us = fixed_now;
    cfg.ticks_us = fixed_ticks;
    cfg.user = x;
    return b32_process_add_win32(x->p, &cfg) == B32_OK;
}

static b32_val U(uint32_t v) { b32_val r; memset(&r, 0, sizeof r); r.u = v; return r; }
static b32_val D(double v) { b32_val r; memset(&r, 0, sizeof r); r.d = v; return r; }

/* calls dll!name with a typed signature; stops the test on a guest fault */
static b32_val callf(ctx *x, const char *dll, const char *name, b32_callconv cc, const char *sig, const b32_val *a)
{
    b32_val r;
    uint32_t fn = b32_proc_lookup(x->p, dll, name, 0);
    memset(&r, 0, sizeof r);
    CHECK(fn != 0);
    if (!fn) return r;
    CHECK_EQ(b32_process_call_sig(x->p, fn, cc, sig, a, &r, NULL), B32_EXIT_NONE);
    return r;
}
#define K(name, sig, a) callf(x, "kernel32.dll", name, B32_STDCALL, sig, a)
#define M(name, sig, a) callf(x, "msvcrt.dll", name, B32_CDECL, sig, a)

static uint32_t gstr(ctx *x, const char *s) { return b32_process_strdup(x->p, s); }

static void t_files(void)
{
    ctx x_, *x = &x_;
    b32_val a[4];
    uint32_t f, buf;
    char raw[64];
    CHECK(setup(x));
    a[0] = U(gstr(x, "w32t")); a[1] = U(0);
    K("CreateDirectoryA", "i(pp)", a);

    /* text mode writes \r\n */
    a[0] = U(gstr(x, "w32t\\a.txt")); a[1] = U(gstr(x, "w"));
    f = M("fopen", "p(pp)", a).u;
    CHECK(f != 0);
    a[0] = U(f); a[1] = U(gstr(x, "a\nb %d\n")); a[2] = U(5);
    CHECK_EQ(M("fprintf", "i(ppi)", a).i, 6);
    a[0] = U(f);
    CHECK_EQ(M("fclose", "i(p)", a).i, 0);

    /* binary read sees them; a path through guest_dir and in another case
     * reaches the same file */
    buf = b32_process_malloc(x->p, 64);
    a[0] = U(gstr(x, "C:\\BRIDGE32\\W32T\\A.TXT")); a[1] = U(gstr(x, "rb"));
    f = M("fopen", "p(pp)", a).u;
    CHECK(f != 0);
    a[0] = U(buf); a[1] = U(1); a[2] = U(64); a[3] = U(f);
    CHECK_EQ(M("fread", "u(puup)", a).u, 8);
    b32_mem_read(b32_process_mem(x->p), buf, raw, 8);
    CHECK(!memcmp(raw, "a\r\nb 5\r\n", 8));
    a[0] = U(f);
    CHECK_EQ(M("fclose", "i(p)", a).i, 0);

    /* text mode reads them back as \n */
    a[0] = U(gstr(x, "w32t/a.txt")); a[1] = U(gstr(x, "r"));
    f = M("fopen", "p(pp)", a).u;
    CHECK(f != 0);
    a[0] = U(buf); a[1] = U(64); a[2] = U(f);
    CHECK_EQ(M("fgets", "p(pip)", a).u, buf);
    CHECK(!strcmp(b32_process_str(x->p, buf), "a\n"));
    CHECK_EQ(M("fgets", "p(pip)", a).u, buf);
    CHECK(!strcmp(b32_process_str(x->p, buf), "b 5\n"));
    CHECK_EQ(M("fgets", "p(pip)", a).u, 0);
    a[0] = U(f);
    CHECK(M("feof", "i(p)", a).i != 0);
    M("fclose", "i(p)", a);

    /* nothing outside the root */
    a[0] = U(gstr(x, "..\\..\\escape.txt")); a[1] = U(0x40000000u); a[2] = U(0); a[3] = U(0);
    {
        b32_val c[7];
        memcpy(c, a, sizeof a);
        c[4] = U(2); c[5] = U(0x80); c[6] = U(0);
        CHECK_EQ(K("CreateFileA", "u(puupuuu)", c).u, 0xFFFFFFFFu);
        CHECK_EQ(K("GetLastError", "u()", NULL).u, 5);
        c[0] = U(gstr(x, "D:\\other\\x.txt"));
        CHECK_EQ(K("CreateFileA", "u(puupuuu)", c).u, 0xFFFFFFFFu);
    }

    a[0] = U(gstr(x, "w32t\\a.txt"));
    CHECK_EQ(M("remove", "i(p)", a).i, 0);
    CHECK_EQ(M("remove", "i(p)", a).i, -1);
    a[0] = U(gstr(x, "w32t"));
    CHECK(K("RemoveDirectoryA", "i(p)", a).i != 0);
    b32_process_destroy(x->p);
}

/* write_dir and protect_programs: writes only under one folder, and never
 * to program files; reads still reach all of root */
static int setup_limited(ctx *x, const char *write_dir)
{
    b32_win32_config cfg;
    memset(x, 0, sizeof *x);
    x->p = b32_process_create(NULL);
    if (!x->p) return 0;
    memset(&cfg, 0, sizeof cfg);
    cfg.root = ".";
    cfg.write_dir = write_dir;
    cfg.protect_programs = 1;
    cfg.user = x;
    return b32_process_add_win32(x->p, &cfg) == B32_OK;
}

static uint32_t gopen(ctx *x, const char *name, const char *mode)
{
    b32_val a[2];
    a[0] = U(gstr(x, name)); a[1] = U(gstr(x, mode));
    return M("fopen", "p(pp)", a).u;
}

static void gclose(ctx *x, uint32_t f)
{
    b32_val a[1];
    a[0] = U(f);
    M("fclose", "i(p)", a);
}

static void t_write_dir(void)
{
    ctx x_, *x = &x_;
    b32_val a[2];
    uint32_t f;

    /* an unlimited process makes the folders and a file outside the mod */
    CHECK(setup(x));
    a[0] = U(gstr(x, "w32w")); a[1] = U(0);
    K("CreateDirectoryA", "i(pp)", a);
    a[0] = U(gstr(x, "w32w\\mod"));
    K("CreateDirectoryA", "i(pp)", a);
    f = gopen(x, "w32w/base.txt", "w");
    CHECK(f != 0);
    gclose(x, f);
    b32_process_destroy(x->p);

    CHECK(setup_limited(x, "w32w/mod"));
    /* inside write_dir */
    f = gopen(x, "w32w/mod/save.txt", "w");
    CHECK(f != 0);
    gclose(x, f);
    f = gopen(x, ".\\w32w\\mod\\save.txt", "a");
    CHECK(f != 0);
    gclose(x, f);
    /* reads reach the rest of root */
    f = gopen(x, "w32w/base.txt", "r");
    CHECK(f != 0);
    gclose(x, f);
    /* writes outside it fail, however the path is spelled */
    CHECK_EQ(gopen(x, "w32w/base.txt", "w"), 0);
    CHECK_EQ(gopen(x, "w32w/base.txt", "r+"), 0);
    CHECK_EQ(gopen(x, "w32w/mod/../base.txt", "w"), 0);
    CHECK_EQ(gopen(x, "w32w/modx.txt", "w"), 0);
    CHECK_EQ(gopen(x, "top.txt", "w"), 0);
    a[0] = U(gstr(x, "w32w/base.txt"));
    CHECK_EQ(M("remove", "i(p)", a).i, -1);
    /* the folder itself can't be removed or renamed */
    a[0] = U(gstr(x, "w32w\\mod"));
    CHECK_EQ(K("RemoveDirectoryA", "i(p)", a).i, 0);
    /* program files can't be made, even in write_dir */
    CHECK_EQ(gopen(x, "w32w/mod/game.dll", "wb"), 0);
    CHECK_EQ(gopen(x, "w32w/mod/GAMEX86.DLL", "wb"), 0);
    CHECK_EQ(gopen(x, "w32w/mod/game.so.1", "wb"), 0);
    CHECK_EQ(gopen(x, "w32w/mod/run.bat. ", "w"), 0);
    a[0] = U(gstr(x, "w32w/mod/save.txt")); a[1] = U(gstr(x, "w32w/mod/save.exe"));
    CHECK_EQ(M("rename", "i(pp)", a).i, -1);
    a[1] = U(gstr(x, "w32w/mod/save2.txt"));
    CHECK_EQ(M("rename", "i(pp)", a).i, 0);
    a[0] = a[1];
    CHECK_EQ(M("remove", "i(p)", a).i, 0);
    b32_process_destroy(x->p);

    /* a write_dir outside root allows no writes at all */
    CHECK(setup_limited(x, "../w32w"));
    CHECK_EQ(gopen(x, "w32w/mod/save.txt", "w"), 0);
    f = gopen(x, "w32w/base.txt", "r");
    CHECK(f != 0);
    gclose(x, f);
    b32_process_destroy(x->p);

    /* clean up */
    CHECK(setup(x));
    a[0] = U(gstr(x, "w32w/base.txt"));
    CHECK_EQ(M("remove", "i(p)", a).i, 0);
    a[0] = U(gstr(x, "w32w\\mod"));
    CHECK(K("RemoveDirectoryA", "i(p)", a).i != 0);
    a[0] = U(gstr(x, "w32w"));
    CHECK(K("RemoveDirectoryA", "i(p)", a).i != 0);
    b32_process_destroy(x->p);
}

static void t_strings(void)
{
    ctx x_, *x = &x_;
    b32_val a[6];
    uint32_t buf, pi, ps, pd;
    double d;
    int32_t i;
    CHECK(setup(x));
    buf = b32_process_malloc(x->p, 128);

    a[0] = U(buf); a[1] = U(gstr(x, "%5.2f|%x|%s|%e")); a[2] = D(3.14159); a[3] = U(255); a[4] = U(gstr(x, "ok"));
    a[5] = D(1e300 * 10);
    CHECK_EQ(M("sprintf", "i(ppdupd)", a).i, 25);
    CHECK(!strcmp(b32_process_str(x->p, buf), " 3.14|ff|ok|1.000000e+301"));

    pi = b32_process_malloc(x->p, 4); ps = b32_process_malloc(x->p, 16); pd = b32_process_malloc(x->p, 8);
    a[0] = U(gstr(x, "  -12 word 2.5e1")); a[1] = U(gstr(x, "%d %15s %lf")); a[2] = U(pi); a[3] = U(ps); a[4] = U(pd);
    CHECK_EQ(M("sscanf", "i(ppppp)", a).i, 3);
    b32_mem_read(b32_process_mem(x->p), pi, &i, 4);
    b32_mem_read(b32_process_mem(x->p), pd, &d, 8);
    CHECK_EQ(i, -12);
    CHECK(!strcmp(b32_process_str(x->p, ps), "word"));
    CHECK(d == 25.0);

    /* out of range sets errno */
    a[0] = U(gstr(x, "1e400")); a[1] = U(0);
    CHECK(M("strtod", "d(pp)", a).d > 1e308);
    CHECK_EQ(b32_mem_read(b32_process_mem(x->p), M("_errno", "p()", NULL).u, &i, 4), B32_OK);
    CHECK_EQ(i, 34);

    /* printf goes to the host's output callback */
    a[0] = U(gstr(x, "hi %d\n")); a[1] = U(3);
    CHECK_EQ(M("printf", "i(pi)", a).i, 5);
    a[0] = U(0);
    M("fflush", "i(p)", a);
    CHECK(!strcmp(x->out, "hi 3\n"));
    CHECK_EQ(x->out_stream, 1);

    CHECK(!strcmp(b32_process_str(x->p, K("GetCommandLineA", "p()", NULL).u), "game.exe +set x 1"));
    b32_process_destroy(x->p);
}

static void t_time(void)
{
    ctx x_, *x = &x_;
    b32_val a[4];
    uint32_t buf, tp;
    CHECK(setup(x));
    a[0] = U(0);
    CHECK_EQ(M("time", "u(p)", a).u, 1700000000u);
    CHECK_EQ(K("GetTickCount", "u()", NULL).u, 123456u);
    tp = b32_process_malloc(x->p, 4);
    b32_mem_write(b32_process_mem(x->p), tp, "\x00\xF1\x53\x65", 4);
    a[0] = U(tp);
    tp = M("gmtime", "p(p)", a).u;
    CHECK(tp != 0);
    buf = b32_process_malloc(x->p, 64);
    a[0] = U(buf); a[1] = U(64); a[2] = U(gstr(x, "%Y-%m-%d %H:%M:%S %a %b %j")); a[3] = U(tp);
    CHECK_EQ(M("strftime", "u(pupp)", a).u, 31);
    CHECK(!strcmp(b32_process_str(x->p, buf), "2023-11-14 22:13:20 Tue Nov 318"));
    b32_process_destroy(x->p);
}

/* A built-in that translated code calls with the guest's x87 state still in
 * the host's x87 (strlen), reporting a fault: the state must be back in
 * the CPU when the run ends. */
static void t_x87_across_fault(void)
{
    ctx x_, *x = &x_;
    b32_mem *m;
    b32_exit_info info;
    uint8_t fx[512];
    uint32_t code = 0x6F000000u, fn, ret = 0;
    static const uint8_t one[10] = { 0, 0, 0, 0, 0, 0, 0, 0x80, 0xFF, 0x3F };
    /* fld1; push 0x10; mov eax, strlen; call eax; add esp, 4; ret */
    uint8_t prog[] = { 0xD9, 0xE8, 0x68, 0x10, 0, 0, 0, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0, 0x83, 0xC4, 0x04, 0xC3 };
    CHECK(setup(x));
    m = b32_process_mem(x->p);
    fn = b32_proc_lookup(x->p, "msvcrt.dll", "strlen", 0);
    CHECK(fn != 0);
    memcpy(prog + 8, &fn, 4);
    CHECK_EQ(b32_mem_map(m, code, 0x1000, B32_PROT_RWX), B32_OK);
    b32_mem_write(m, code, prog, sizeof prog);
    memset(&info, 0, sizeof info);
    CHECK_EQ(b32_process_call(x->p, code, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_PAGE_FAULT);
    CHECK_EQ(info.fault_addr, 0x10);
    b32_cpu_get_fxstate(b32_process_cpu(x->p), fx);
    CHECK_EQ((fx[3] >> 3) & 7, 7);          /* one value on the stack */
    CHECK_EQ(fx[4], 0x80);
    CHECK(!memcmp(fx + 32, one, 10));
    b32_process_destroy(x->p);
}

/* A built-in that returns a double (sqrt), called from translated code with
 * the guest's x87 state in the host's x87: once with the register stack
 * empty and once with a value on it. The x87 state at the end must be what
 * the interpreter leaves, the status flags from before the calls included. */
static void t_x87_fp_leaf(void)
{
    uint8_t fx[2][512];
    int pass;
    /* fld1; fldpi; fdivp; fstp st(0)        (inexact stays set, stack empty)
     * push 0x40000000; push 0; mov eax, sqrt; call eax; add esp, 8
     * fld1
     * push 0x40080000; push 0; mov eax, sqrt; call eax; add esp, 8
     * ret */
    uint8_t prog[] = {
        0xD9, 0xE8, 0xD9, 0xEB, 0xDE, 0xF9, 0xDD, 0xD8,
        0x68, 0, 0, 0, 0x40, 0x6A, 0, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0, 0x83, 0xC4, 0x08,
        0xD9, 0xE8,
        0x68, 0, 0, 0x08, 0x40, 0x6A, 0, 0xB8, 0, 0, 0, 0, 0xFF, 0xD0, 0x83, 0xC4, 0x08,
        0xC3
    };
    for (pass = 0; pass < 2; pass++) {
        ctx x_, *x = &x_;
        b32_mem *m;
        b32_exit_info info;
        uint32_t code = 0x6F000000u, fn, ret = 0;
        CHECK(setup(x));
        b32_cpu_set_jit(b32_process_cpu(x->p), pass);
        m = b32_process_mem(x->p);
        fn = b32_proc_lookup(x->p, "msvcrt.dll", "sqrt", 0);
        CHECK(fn != 0);
        memcpy(prog + 16, &fn, 4);
        memcpy(prog + 35, &fn, 4);
        CHECK_EQ(b32_mem_map(m, code, 0x1000, B32_PROT_RWX), B32_OK);
        b32_mem_write(m, code, prog, sizeof prog);
        memset(&info, 0, sizeof info);
        CHECK_EQ(b32_process_call(x->p, code, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_NONE);
        b32_cpu_get_fxstate(b32_process_cpu(x->p), fx[pass]);
        CHECK_EQ((fx[pass][3] >> 3) & 7, 5);        /* three values on the stack */
        CHECK(fx[pass][2] & 0x20);                  /* inexact, from the division */
        b32_process_destroy(x->p);
    }
    /* control, status and tag words, and the registers; not fip/fdp */
    CHECK(!memcmp(fx[0], fx[1], 6));
    CHECK(!memcmp(fx[0] + 32, fx[1] + 32, 128));
}

/* Translated code calls plain call-bridge leaves itself (call_fn_dir in
 * jit.c): the arguments in one page and across two, a function with no
 * result, and one that faults. The interpreter must agree. */
static void t_direct_call(void)
{
    uint32_t out[2][4];
    int pass;
    for (pass = 0; pass < 2; pass++) {
        ctx x_, *x = &x_;
        b32_mem *m;
        b32_exit_info info;
        const uint32_t code = 0x6F000000u, data = 0x6F001000u, stk = 0x6F100000u;
        uint32_t f_strlen, f_strcmp, f_enter, f_memset, ret = 0;
        uint8_t prog[160], *q = prog;
        CHECK(setup(x));
        b32_cpu_set_jit(b32_process_cpu(x->p), pass);
        m = b32_process_mem(x->p);
        f_strlen = b32_proc_lookup(x->p, "msvcrt.dll", "strlen", 0);
        f_strcmp = b32_proc_lookup(x->p, "msvcrt.dll", "strcmp", 0);
        f_memset = b32_proc_lookup(x->p, "msvcrt.dll", "memset", 0);
        f_enter = b32_proc_lookup(x->p, "kernel32.dll", "EnterCriticalSection", 0);
        CHECK(f_strlen && f_strcmp && f_memset && f_enter);
#define B1(v) (*q++ = (uint8_t)(v))
#define D4(v) do { uint32_t v_ = (v); memcpy(q, &v_, 4); q += 4; } while (0)
#define CALL(f) do { B1(0xB8); D4(f); B1(0xFF); B1(0xD0); } while (0)        /* mov eax, f; call eax */
#define OUT(i) do { B1(0xA3); D4(data + 0x100 + 4 * (i)); } while (0)        /* mov [out + 4i], eax */
        B1(0x55); B1(0x89); B1(0xE5);                               /* push ebp; mov ebp, esp */
        B1(0x68); D4(data); CALL(f_strlen); B1(0x83); B1(0xC4); B1(4); OUT(0);
        B1(0xBC); D4(stk + 0x1004);                                 /* mov esp: the arguments straddle two pages */
        B1(0x68); D4(data + 8); B1(0x68); D4(data); CALL(f_strcmp); OUT(1);
        B1(0x89); B1(0xEC);                                         /* mov esp, ebp */
        B1(0x68); D4(data + 0x40); CALL(f_enter); OUT(2);           /* no result: eax stays */
        B1(0x6A); B1(4); B1(0x6A); B1(0x41); B1(0x68); D4(data + 0x80); CALL(f_memset); B1(0x83); B1(0xC4); B1(12);
        B1(0xA1); D4(data + 0x80); OUT(3);                          /* what memset wrote */
        B1(0x5D); B1(0xC3);                                         /* pop ebp; ret */
        CHECK_EQ(b32_mem_map(m, code, 0x2000, B32_PROT_RWX), B32_OK);
        CHECK_EQ(b32_mem_map(m, stk, 0x2000, B32_PROT_RW), B32_OK);
        b32_mem_write(m, code, prog, (size_t)(q - prog));
        b32_mem_write(m, data, "hello\0\0\0help", 13);
        memset(&info, 0, sizeof info);
        CHECK_EQ(b32_process_call(x->p, code, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_NONE);
        b32_mem_read(m, data + 0x100, out[pass], 16);
        CHECK_EQ(out[pass][0], 5);
        CHECK_EQ((int32_t)out[pass][1], -1);                        /* "hello" < "help" */
        CHECK_EQ(out[pass][2], f_enter);
        CHECK_EQ(out[pass][3], 0x41414141u);

        /* strlen of an address that is not mapped */
        q = prog;
        B1(0x6A); B1(0x10); CALL(f_strlen); B1(0x83); B1(0xC4); B1(4); B1(0xC3);
        b32_mem_write(m, code + 0x800, prog, (size_t)(q - prog));
        memset(&info, 0, sizeof info);
        CHECK_EQ(b32_process_call(x->p, code + 0x800, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_PAGE_FAULT);
        CHECK_EQ(info.fault_addr, 0x10);
        CHECK(info.hle_index >= 0);
#undef B1
#undef D4
#undef CALL
#undef OUT
        b32_process_destroy(x->p);
    }
    CHECK(!memcmp(out[0], out[1], sizeof out[0]));
}

/* More host functions that translated code calls as leaves: number and
 * character conversions, as a formatting loop makes them. */
static void t_leaf_calls(void)
{
    uint32_t out[2][8];
    char text[2][3][16];
    int pass;
    for (pass = 0; pass < 2; pass++) {
        ctx x_, *x = &x_;
        b32_mem *m;
        b32_exit_info info;
        const uint32_t code = 0x6F000000u, data = 0x6F001000u;
        uint32_t f_itoa, f_towupper, f_isctype, f_mbmax, f_len, f_m2w, f_w2m, ret = 0;
        uint8_t prog[256], *q = prog;
        CHECK(setup(x));
        b32_cpu_set_jit(b32_process_cpu(x->p), pass);
        m = b32_process_mem(x->p);
        f_itoa = b32_proc_lookup(x->p, "msvcrt.dll", "_itoa", 0);
        f_towupper = b32_proc_lookup(x->p, "msvcrt.dll", "towupper", 0);
        f_isctype = b32_proc_lookup(x->p, "msvcrt.dll", "_isctype", 0);
        f_mbmax = b32_proc_lookup(x->p, "msvcrt.dll", "__p___mb_cur_max", 0);
        f_len = b32_proc_lookup(x->p, "kernel32.dll", "lstrlenA", 0);
        f_m2w = b32_proc_lookup(x->p, "kernel32.dll", "MultiByteToWideChar", 0);
        f_w2m = b32_proc_lookup(x->p, "kernel32.dll", "WideCharToMultiByte", 0);
        CHECK(f_itoa && f_towupper && f_isctype && f_mbmax && f_len && f_m2w && f_w2m);
#define B1(v) (*q++ = (uint8_t)(v))
#define D4(v) do { uint32_t v_ = (v); memcpy(q, &v_, 4); q += 4; } while (0)
#define CALL(f) do { B1(0xB8); D4(f); B1(0xFF); B1(0xD0); } while (0)        /* mov eax, f; call eax */
#define OUT(i) do { B1(0xA3); D4(data + 0x100 + 4 * (i)); } while (0)        /* mov [out + 4i], eax */
#define PUSH(v) do { B1(0x68); D4(v); } while (0)
#define POP(n) do { B1(0x83); B1(0xC4); B1(n); } while (0)                   /* add esp, n */
        PUSH(10); PUSH(data + 0x80); PUSH((uint32_t)-12345); CALL(f_itoa); POP(12); OUT(0);
        PUSH(0x61); CALL(f_towupper); POP(4); OUT(1);
        PUSH(4); PUSH(0x35); CALL(f_isctype); POP(8); OUT(2);               /* _DIGIT */
        CALL(f_mbmax); B1(0x8B); B1(0x00); OUT(3);                          /* mov eax, [eax] */
        PUSH(data); CALL(f_len); OUT(4);                                    /* stdcall from here on */
        PUSH(16); PUSH(data + 0x40); PUSH((uint32_t)-1); PUSH(data); PUSH(0); PUSH(0); CALL(f_m2w); OUT(5);
        PUSH(0); PUSH(0); PUSH(16); PUSH(data + 0xC0); PUSH((uint32_t)-1); PUSH(data + 0x40); PUSH(0); PUSH(0);
        CALL(f_w2m); OUT(6);
        B1(0x89); B1(0xE0); B1(0x2B); B1(0x05); D4(data + 0x120); OUT(7);   /* mov eax, esp; sub eax, [esp0] */
        B1(0xC3);
        CHECK_EQ(b32_mem_map(m, code, 0x2000, B32_PROT_RWX), B32_OK);
        /* esp at entry, for the balance at the end */
        {
            uint8_t pre[8] = { 0x89, 0x25 };                                /* mov [esp0], esp */
            uint32_t a = data + 0x120;
            memcpy(pre + 2, &a, 4);
            b32_mem_write(m, code, pre, 6);
        }
        b32_mem_write(m, code + 6, prog, (size_t)(q - prog));
        b32_mem_write(m, data, "hello", 6);
        memset(&info, 0, sizeof info);
        CHECK_EQ(b32_process_call(x->p, code, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_NONE);
        b32_mem_read(m, data + 0x100, out[pass], 32);
        b32_mem_read(m, data + 0x80, text[pass][0], 16);
        b32_mem_read(m, data + 0x40, text[pass][1], 16);
        b32_mem_read(m, data + 0xC0, text[pass][2], 16);
        CHECK_EQ(out[pass][0], data + 0x80);
        CHECK(!strcmp(text[pass][0], "-12345"));
        CHECK_EQ(out[pass][1], 0x41);
        CHECK(out[pass][2] != 0);
        CHECK_EQ(out[pass][3], 1);
        CHECK_EQ(out[pass][4], 5);
        CHECK_EQ(out[pass][5], 6);
        CHECK(!memcmp(text[pass][1], "h\0e\0l\0l\0o\0\0", 12));
        CHECK_EQ(out[pass][6], 6);
        CHECK(!strcmp(text[pass][2], "hello"));
        CHECK_EQ(out[pass][7], 0);
#undef B1
#undef D4
#undef CALL
#undef OUT
#undef PUSH
#undef POP
        b32_process_destroy(x->p);
    }
    CHECK(!memcmp(out[0], out[1], sizeof out[0]));
    CHECK(!memcmp(text[0], text[1], sizeof text[0]));
}

/* Math functions whose host side does not use the x87 are called with the
 * guest's x87 state still in the host's (leaf kind 4, call_fn_fd in jit.c).
 * Each one is called with the register stack empty, partly filled and
 * full; a host function that did use the x87 would show with the full
 * stack. The interpreter must agree, register stack overflow included. */
static void t_x87_fp_direct(void)
{
    static const char *const names[] = {
        "sin", "cos", "tan", "asin", "acos", "atan", "sinh", "cosh", "tanh", "exp", "log", "log10",
        "sqrt", "floor", "ceil", "fabs", "atan2", "pow", "fmod", "_hypot", "ldexp", "frexp", "modf"
    };
    static const int depth[] = { 0, 3, 7, 8 };
    size_t n, d;
    for (n = 0; n < sizeof names / sizeof names[0]; n++) {
        for (d = 0; d < sizeof depth / sizeof depth[0]; d++) {
            uint8_t fx[2][512];
            uint32_t eax[2];
            int pass;
            for (pass = 0; pass < 2; pass++) {
                ctx x_, *x = &x_;
                b32_mem *m;
                b32_exit_info info;
                const uint32_t code = 0x6F000000u, data = 0x6F001000u;
                uint32_t fn, ret = 0;
                uint8_t prog[96], *q = prog;
                int k;
                CHECK(setup(x));
                b32_cpu_set_jit(b32_process_cpu(x->p), pass);
                m = b32_process_mem(x->p);
                fn = b32_proc_lookup(x->p, "msvcrt.dll", names[n], 0);
                CHECK(fn != 0);
                for (k = 0; k < depth[d]; k++) { *q++ = 0xD9; *q++ = 0xE8; }        /* fld1 */
                /* the arguments: 0.5, then a double that is also a valid
                 * pointer (frexp, modf) and an int (ldexp) in its low half */
                *q++ = 0x68; memcpy(q, "\0\0\0\x40", 4); q += 4;                    /* push 0x40000000 */
                *q++ = 0x68; memcpy(q, &data, 4); q += 4;                           /* push data */
                *q++ = 0x68; memcpy(q, "\0\0\xE0\x3F", 4); q += 4;                  /* push 0x3FE00000 */
                *q++ = 0x6A; *q++ = 0;                                              /* push 0 */
                *q++ = 0xB8; memcpy(q, &fn, 4); q += 4; *q++ = 0xFF; *q++ = 0xD0;   /* mov eax, fn; call eax */
                *q++ = 0x83; *q++ = 0xC4; *q++ = 16;                                /* add esp, 16 */
                *q++ = 0xC3;
                CHECK_EQ(b32_mem_map(m, code, 0x2000, B32_PROT_RWX), B32_OK);
                b32_mem_write(m, code, prog, (size_t)(q - prog));
                memset(&info, 0, sizeof info);
                CHECK_EQ(b32_process_call(x->p, code, B32_CDECL, NULL, 0, &ret, &info), B32_EXIT_NONE);
                b32_cpu_get_fxstate(b32_process_cpu(x->p), fx[pass]);
                eax[pass] = ret;
                b32_process_destroy(x->p);
            }
            /* control, status and tag words, and the registers; not fip/fdp */
            if (memcmp(fx[0], fx[1], 6) || memcmp(fx[0] + 32, fx[1] + 32, 128))
                printf("  %s with %d on the stack\n", names[n], depth[d]);
            CHECK(!memcmp(fx[0], fx[1], 6));
            CHECK(!memcmp(fx[0] + 32, fx[1] + 32, 128));
            CHECK_EQ(eax[0], eax[1]);
        }
    }
}

static void t_fpcontrol(void)
{
    ctx x_, *x = &x_;
    b32_val a[2];
    b32_cpu *cpu;
    CHECK(setup(x));
    cpu = b32_process_cpu(x->p);
    CHECK_EQ(cpu->fpu.cw, 0x027F);
    /* what msvcrt reports for Windows' default */
    a[0] = U(0); a[1] = U(0);
    CHECK_EQ(M("_controlfp", "u(uu)", a).u, 0x9001F);
    /* truncation and 24-bit precision */
    a[0] = U(0x300 | 0x20000); a[1] = U(0x300 | 0x30000);
    CHECK_EQ(M("_controlfp", "u(uu)", a).u, 0xA031F);
    CHECK_EQ(cpu->fpu.cw, 0x0C7F);
    CHECK_EQ(cpu->mxcsr & 0x6000, 0x6000);
    /* unmask zero divide */
    a[0] = U(0); a[1] = U(0x08);
    M("_controlfp", "u(uu)", a);
    CHECK_EQ(cpu->fpu.cw & 0x04, 0);
    M("_fpreset", "v()", NULL);
    CHECK_EQ(cpu->fpu.cw, 0x027F);
    b32_process_destroy(x->p);
}

/*
 * setjmp/longjmp from guest code (nasm, bits 32):
 *
 *   push ebx/esi/edi/ebp; esi = setjmp, edi = longjmp, ebx = buf (args)
 *   mov dword [ebx+68],0
 *   push ebx; call esi; add esp,4
 *   inc dword [ebx+68]
 *   test eax,eax; jnz done
 *   push 7; push ebx; call edi; ud2
 *   done: eax |= [ebx+68] << 8; pop ...; ret
 */
static const uint8_t sj_code[] = {
    0x53, 0x56, 0x57, 0x55, 0x8b, 0x74, 0x24, 0x14, 0x8b, 0x7c, 0x24, 0x18, 0x8b, 0x5c, 0x24, 0x1c,
    0xc7, 0x43, 0x44, 0x00, 0x00, 0x00, 0x00, 0x53, 0xff, 0xd6, 0x83, 0xc4, 0x04, 0xff, 0x43, 0x44,
    0x85, 0xc0, 0x75, 0x07, 0x6a, 0x07, 0x53, 0xff, 0xd7, 0x0f, 0x0b, 0x8b, 0x4b, 0x44, 0xc1, 0xe1,
    0x08, 0x09, 0xc8, 0x5d, 0x5f, 0x5e, 0x5b, 0xc3,
};

static void t_setjmp(void)
{
    ctx x_, *x = &x_;
    b32_mem *m;
    b32_val a[3], r;
    uint32_t code, esp;
    CHECK(setup(x));
    m = b32_process_mem(x->p);
    code = b32_mem_find_free(m, 0x01000000u, 0x1000);
    CHECK(code && b32_mem_map(m, code, 0x1000, B32_PROT_RWX) == B32_OK);
    b32_mem_write(m, code, sj_code, sizeof sj_code);
    esp = b32_cpu_get_reg(b32_process_cpu(x->p), B32_ESP);
    a[0] = U(b32_proc_lookup(x->p, "msvcrt.dll", "_setjmp", 0));
    a[1] = U(b32_proc_lookup(x->p, "msvcrt.dll", "longjmp", 0));
    a[2] = U(b32_process_malloc(x->p, 80));
    CHECK(a[0].u && a[1].u);
    CHECK_EQ(b32_process_call_sig(x->p, code, B32_CDECL, "u(ppp)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.u, 0x207);
    CHECK_EQ(b32_cpu_get_reg(b32_process_cpu(x->p), B32_ESP), esp);
    b32_process_destroy(x->p);
}

static void t_memory_modules(void)
{
    ctx x_, *x = &x_;
    b32_val a[4];
    uint32_t h, blk, v;
    CHECK(setup(x));

    h = K("GetProcessHeap", "u()", NULL).u;
    CHECK(h != 0);
    a[0] = U(h); a[1] = U(8); a[2] = U(100);       /* HEAP_ZERO_MEMORY */
    blk = K("HeapAlloc", "p(uuu)", a).u;
    CHECK(blk != 0);
    a[2] = U(blk);
    CHECK_EQ(K("HeapSize", "u(uup)", a).u, 100);
    CHECK(K("HeapFree", "i(uup)", a).i != 0);

    /* reserve, then commit part of it */
    a[0] = U(0); a[1] = U(0x100000); a[2] = U(0x2000); a[3] = U(1);
    v = K("VirtualAlloc", "p(puuu)", a).u;
    CHECK(v != 0 && (v & 0xFFFF) == 0);
    a[0] = U(v + 0x3000); a[1] = U(0x1000); a[2] = U(0x1000); a[3] = U(4);
    CHECK_EQ(K("VirtualAlloc", "p(puuu)", a).u, v + 0x3000);
    CHECK_EQ(b32_mem_write(b32_process_mem(x->p), v + 0x3000, "x", 1), B32_OK);
    a[0] = U(v); a[1] = U(0); a[2] = U(0x8000);
    CHECK(K("VirtualFree", "i(puu)", a).i != 0);

    a[0] = U(gstr(x, "KERNEL32.DLL"));
    h = K("GetModuleHandleA", "u(p)", a).u;
    CHECK(h != 0);
    a[0] = U(h); a[1] = U(gstr(x, "GetTickCount"));
    v = K("GetProcAddress", "p(up)", a).u;
    CHECK_EQ(v, b32_proc_lookup(x->p, "kernel32.dll", "GetTickCount", 0));
    a[1] = U(gstr(x, "NoSuchFunction"));
    CHECK_EQ(K("GetProcAddress", "p(up)", a).u, 0);
    a[0] = U(gstr(x, "missing.dll"));
    CHECK_EQ(K("LoadLibraryA", "u(p)", a).u, 0);
    b32_process_destroy(x->p);
}

/*
 * Structured exceptions, from guest code assembled with nasm:
 *
 * bits 32
 * org 0x30000000
 * ; 0x00 av_continue: l() -> edx = exception code, eax = 42
 * av_continue:
 *   push av_handler
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   xor ecx, ecx
 *   mov ecx, [0]
 *   mov eax, ecx
 *   pop dword [fs:0]
 *   add esp, 4
 *   ret
 * av_handler:
 *   mov eax, [esp+12]
 *   mov dword [eax+0xAC], 42
 *   add dword [eax+0xB8], 6
 *   mov ecx, [esp+4]
 *   mov ecx, [ecx]
 *   mov [eax+0xA8], ecx
 *   xor eax, eax
 *   ret
 * ; raise_continue(RaiseException): u(p) -> 7
 * raise_continue:
 *   push rc_handler
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   push 0
 *   push 0
 *   push 0
 *   push 0xE0000001
 *   call [esp+28]
 *   pop dword [fs:0]
 *   add esp, 4
 *   ret
 * rc_handler:
 *   mov eax, [esp+12]
 *   mov dword [eax+0xB0], 7
 *   xor eax, eax
 *   ret
 * ; eh3(data, _except_handler3, _abnormal_termination): u(ppp) -> 0x55
 * eh3:
 *   push ebp
 *   mov ebp, esp
 *   push -1
 *   push scopetable
 *   push dword [ebp+12]
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   sub esp, 8
 *   push ebx
 *   push esi
 *   push edi
 *   mov [ebp-0x18], esp
 *   mov dword [ebp-4], 0
 *   mov dword [ebp-4], 1
 *   mov ecx, [0]
 *   mov eax, 0x99
 *   jmp eh3_out
 * eh3_except:
 *   mov esp, [ebp-0x18]
 *   mov dword [ebp-4], -1
 *   mov eax, 0x55
 * eh3_out:
 *   mov ecx, [ebp-0x10]
 *   mov [fs:0], ecx
 *   pop edi
 *   pop esi
 *   pop ebx
 *   mov esp, ebp
 *   pop ebp
 *   ret
 * eh3_filter:
 *   mov ecx, [ebp+8]
 *   mov eax, [ecx+12]
 *   inc eax
 *   mov [ecx+12], eax
 *   mov [ecx], eax
 *   mov eax, [ebp-0x14]
 *   mov eax, [eax]
 *   mov eax, [eax]
 *   mov [ecx+8], eax
 *   mov eax, 1
 *   ret
 * eh3_finally:
 *   mov ecx, [ebp+8]
 *   mov eax, [ecx+12]
 *   inc eax
 *   mov [ecx+12], eax
 *   mov [ecx+4], eax
 *   call [ebp+16]
 *   mov ecx, [ebp+8]
 *   mov [ecx+16], eax
 *   ret
 * scopetable:
 *   dd -1, eh3_filter, eh3_except
 *   dd 0, 0, eh3_finally
 * ; cxx(_CxxThrowException, RtlUnwind, data): u(ppp) -> obj
 * cxx:
 *   push ebp
 *   push ebx
 *   mov ebx, [esp+20]
 *   mov eax, [esp+16]
 *   mov [ebx+8], eax
 *   push ebx
 *   push cxx_resume
 *   push cxx_handler
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   push ebx
 *   push 0
 *   push inner_handler
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   push 0x1234
 *   push 0x5678
 *   call [esp+52]
 *   ud2
 * cxx_resume:
 *   pop dword [fs:0]
 *   add esp, 12
 *   mov eax, [ebx+4]
 *   pop ebx
 *   pop ebp
 *   ret
 * cxx_handler:
 *   mov eax, [esp+4]
 *   test dword [eax+4], 6
 *   jnz .search
 *   mov ecx, [esp+8]
 *   mov edx, [ecx+12]
 *   mov ebx, [eax]
 *   mov [edx], ebx
 *   mov ebx, [eax+24]
 *   mov [edx+4], ebx
 *   mov ebx, edx
 *   mov ebp, ecx
 *   push 0
 *   push eax
 *   push 0
 *   push ecx
 *   call [edx+8]
 *   mov esp, ebp
 *   jmp [ebp+8]
 * .search:
 *   mov eax, 1
 *   ret
 * inner_handler:
 *   mov eax, [esp+4]
 *   test dword [eax+4], 6
 *   jz .s
 *   mov ecx, [esp+8]
 *   mov ecx, [ecx+12]
 *   inc dword [ecx+12]
 * .s:
 *   mov eax, 1
 *   ret
 * ; declined(): an AV whose only handler searches on
 * declined:
 *   push inner_handler
 *   push dword [fs:0]
 *   mov [fs:0], esp
 *   mov eax, [0]
 *   pop dword [fs:0]
 *   add esp, 4
 *   ret
 */
static const uint8_t seh_code[] = {
    0x68, 0x28, 0x00, 0x00, 0x30, 0x64, 0xff, 0x35, 0x00, 0x00, 0x00, 0x00, 0x64, 0x89, 0x25, 0x00, 
    0x00, 0x00, 0x00, 0x31, 0xc9, 0x8b, 0x0d, 0x00, 0x00, 0x00, 0x00, 0x89, 0xc8, 0x64, 0x8f, 0x05, 
    0x00, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x04, 0xc3, 0x8b, 0x44, 0x24, 0x0c, 0xc7, 0x80, 0xac, 0x00, 
    0x00, 0x00, 0x2a, 0x00, 0x00, 0x00, 0x83, 0x80, 0xb8, 0x00, 0x00, 0x00, 0x06, 0x8b, 0x4c, 0x24, 
    0x04, 0x8b, 0x09, 0x89, 0x88, 0xa8, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xc3, 0x68, 0x79, 0x00, 0x00, 
    0x30, 0x64, 0xff, 0x35, 0x00, 0x00, 0x00, 0x00, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x6a, 
    0x00, 0x6a, 0x00, 0x6a, 0x00, 0x68, 0x01, 0x00, 0x00, 0xe0, 0xff, 0x54, 0x24, 0x1c, 0x64, 0x8f, 
    0x05, 0x00, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x04, 0xc3, 0x8b, 0x44, 0x24, 0x0c, 0xc7, 0x80, 0xb0, 
    0x00, 0x00, 0x00, 0x07, 0x00, 0x00, 0x00, 0x31, 0xc0, 0xc3, 0x55, 0x89, 0xe5, 0x6a, 0xff, 0x68, 
    0x1c, 0x01, 0x00, 0x30, 0xff, 0x75, 0x0c, 0x64, 0xff, 0x35, 0x00, 0x00, 0x00, 0x00, 0x64, 0x89, 
    0x25, 0x00, 0x00, 0x00, 0x00, 0x83, 0xec, 0x08, 0x53, 0x56, 0x57, 0x89, 0x65, 0xe8, 0xc7, 0x45, 
    0xfc, 0x00, 0x00, 0x00, 0x00, 0xc7, 0x45, 0xfc, 0x01, 0x00, 0x00, 0x00, 0x8b, 0x0d, 0x00, 0x00, 
    0x00, 0x00, 0xb8, 0x99, 0x00, 0x00, 0x00, 0xeb, 0x0f, 0x8b, 0x65, 0xe8, 0xc7, 0x45, 0xfc, 0xff, 
    0xff, 0xff, 0xff, 0xb8, 0x55, 0x00, 0x00, 0x00, 0x8b, 0x4d, 0xf0, 0x64, 0x89, 0x0d, 0x00, 0x00, 
    0x00, 0x00, 0x5f, 0x5e, 0x5b, 0x89, 0xec, 0x5d, 0xc3, 0x8b, 0x4d, 0x08, 0x8b, 0x41, 0x0c, 0x40, 
    0x89, 0x41, 0x0c, 0x89, 0x01, 0x8b, 0x45, 0xec, 0x8b, 0x00, 0x8b, 0x00, 0x89, 0x41, 0x08, 0xb8, 
    0x01, 0x00, 0x00, 0x00, 0xc3, 0x8b, 0x4d, 0x08, 0x8b, 0x41, 0x0c, 0x40, 0x89, 0x41, 0x0c, 0x89, 
    0x41, 0x04, 0xff, 0x55, 0x10, 0x8b, 0x4d, 0x08, 0x89, 0x41, 0x10, 0xc3, 0xff, 0xff, 0xff, 0xff, 
    0xe9, 0x00, 0x00, 0x30, 0xc9, 0x00, 0x00, 0x30, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 
    0x05, 0x01, 0x00, 0x30, 0x55, 0x53, 0x8b, 0x5c, 0x24, 0x14, 0x8b, 0x44, 0x24, 0x10, 0x89, 0x43, 
    0x08, 0x53, 0x68, 0x80, 0x01, 0x00, 0x30, 0x68, 0x90, 0x01, 0x00, 0x30, 0x64, 0xff, 0x35, 0x00, 
    0x00, 0x00, 0x00, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0x53, 0x6a, 0x00, 0x68, 0xc6, 0x01, 
    0x00, 0x30, 0x64, 0xff, 0x35, 0x00, 0x00, 0x00, 0x00, 0x64, 0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 
    0x68, 0x34, 0x12, 0x00, 0x00, 0x68, 0x78, 0x56, 0x00, 0x00, 0xff, 0x54, 0x24, 0x34, 0x0f, 0x0b, 
    0x64, 0x8f, 0x05, 0x00, 0x00, 0x00, 0x00, 0x83, 0xc4, 0x0c, 0x8b, 0x43, 0x04, 0x5b, 0x5d, 0xc3, 
    0x8b, 0x44, 0x24, 0x04, 0xf7, 0x40, 0x04, 0x06, 0x00, 0x00, 0x00, 0x75, 0x23, 0x8b, 0x4c, 0x24, 
    0x08, 0x8b, 0x51, 0x0c, 0x8b, 0x18, 0x89, 0x1a, 0x8b, 0x58, 0x18, 0x89, 0x5a, 0x04, 0x89, 0xd3, 
    0x89, 0xcd, 0x6a, 0x00, 0x50, 0x6a, 0x00, 0x51, 0xff, 0x52, 0x08, 0x89, 0xec, 0xff, 0x65, 0x08, 
    0xb8, 0x01, 0x00, 0x00, 0x00, 0xc3, 0x8b, 0x44, 0x24, 0x04, 0xf7, 0x40, 0x04, 0x06, 0x00, 0x00, 
    0x00, 0x74, 0x0a, 0x8b, 0x4c, 0x24, 0x08, 0x8b, 0x49, 0x0c, 0xff, 0x41, 0x0c, 0xb8, 0x01, 0x00, 
    0x00, 0x00, 0xc3, 0x68, 0xc6, 0x01, 0x00, 0x30, 0x64, 0xff, 0x35, 0x00, 0x00, 0x00, 0x00, 0x64, 
    0x89, 0x25, 0x00, 0x00, 0x00, 0x00, 0xa1, 0x00, 0x00, 0x00, 0x00, 0x64, 0x8f, 0x05, 0x00, 0x00, 
    0x00, 0x00, 0x83, 0xc4, 0x04, 0xc3
};
enum { SEH_BASE = 0x30000000u, S_AV = 0x00, S_RAISE = 0x4C, S_EH3 = 0x8A, S_CXX = 0x134, S_DECLINED = 0x1E3 };

static void t_seh(void)
{
    ctx x_, *x = &x_;
    b32_mem *m;
    b32_val a[3], r;
    b32_exit_info info;
    uint32_t esp, data, d[5];
    CHECK(setup(x));
    m = b32_process_mem(x->p);
    CHECK_EQ(b32_mem_map(m, SEH_BASE, 0x1000, B32_PROT_RWX), B32_OK);
    b32_mem_write(m, SEH_BASE, seh_code, sizeof seh_code);
    esp = b32_cpu_get_reg(b32_process_cpu(x->p), B32_ESP);

    /* a fault the handler fixes up and continues from */
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE + S_AV, B32_CDECL, "l()", NULL, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.ul, 0xC00000050000002Aull);

    /* RaiseException, continued */
    a[0] = U(b32_proc_lookup(x->p, "kernel32.dll", "RaiseException", 0));
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE + S_RAISE, B32_CDECL, "u(p)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.u, 7);

    /* __try/__except around __try/__finally, through _except_handler3:
     * the filter runs first, then the __finally, then the __except block */
    data = b32_process_calloc(x->p, 32);
    a[0] = U(data);
    a[1] = U(b32_proc_lookup(x->p, "msvcrt.dll", "_except_handler3", 0));
    a[2] = U(b32_proc_lookup(x->p, "msvcrt.dll", "_abnormal_termination", 0));
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE + S_EH3, B32_CDECL, "u(ppp)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.u, 0x55);
    b32_mem_read(m, data, d, sizeof d);
    CHECK_EQ(d[0], 1);
    CHECK_EQ(d[1], 2);
    CHECK_EQ(d[2], 0xC0000005u);
    CHECK_EQ(d[4], 1);

    /* a C++ throw caught by a handler that unwinds with RtlUnwind: the inner
     * frame's handler sees the unwind once */
    data = b32_process_calloc(x->p, 32);
    a[0] = U(b32_proc_lookup(x->p, "msvcrt.dll", "_CxxThrowException", 0));
    a[1] = U(b32_proc_lookup(x->p, "kernel32.dll", "RtlUnwind", 0));
    a[2] = U(data);
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE + S_CXX, B32_CDECL, "u(ppp)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.u, 0x5678);
    b32_mem_read(m, data, d, sizeof d);
    CHECK_EQ(d[0], 0xE06D7363u);
    CHECK_EQ(d[3], 1);

    /* every handler declines: the run stops */
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE + S_DECLINED, B32_CDECL, "u()", NULL, &r, &info), B32_EXIT_HOST);
    CHECK(strstr(b32_process_last_error(x->p), "unhandled exception c0000005") != NULL);

    /* the chain and the stack are as they were */
    b32_mem_read(m, B32_TEB_ADDR, &data, 4);
    CHECK_EQ(data, 0xFFFFFFFFu);
    CHECK_EQ(b32_cpu_get_reg(b32_process_cpu(x->p), B32_ESP), esp);
    b32_process_destroy(x->p);
}

static void t_seh_none(void)
{
    ctx x_, *x = &x_;
    b32_mem *m;
    b32_val r;
    b32_exit_info info;
    static const uint8_t code[] = { 0xA1, 0x10, 0x00, 0x00, 0x00, 0xC3 };   /* mov eax,[0x10]; ret */
    CHECK(setup(x));
    m = b32_process_mem(x->p);
    CHECK_EQ(b32_mem_map(m, SEH_BASE, 0x1000, B32_PROT_RWX), B32_OK);
    b32_mem_write(m, SEH_BASE, code, sizeof code);
    /* no handler: the fault reaches the host as before */
    CHECK_EQ(b32_process_call_sig(x->p, SEH_BASE, B32_CDECL, "u()", NULL, &r, &info), B32_EXIT_PAGE_FAULT);
    CHECK_EQ(info.fault_addr, 0x10);
    /* RaiseException with no handler stops the run */
    {
        b32_val a[4];
        a[0] = U(0xE0000002u); a[1] = U(0); a[2] = U(0); a[3] = U(0);
        CHECK_EQ(b32_process_call_sig(x->p, b32_proc_lookup(x->p, "kernel32.dll", "RaiseException", 0),
                                      B32_STDCALL, "v(uuup)", a, &r, &info), B32_EXIT_HOST);
    }
    b32_process_destroy(x->p);
}

B32T_SUITE(b32t_win32) = {
    { "win32.files", t_files },
    { "win32.write_dir", t_write_dir },
    { "win32.strings", t_strings },
    { "win32.time", t_time },
    { "win32.fpcontrol", t_fpcontrol },
    { "win32.x87_across_fault", t_x87_across_fault },
    { "win32.x87_fp_leaf", t_x87_fp_leaf },
    { "win32.x87_fp_direct", t_x87_fp_direct },
    { "win32.direct_call", t_direct_call },
    { "win32.leaf_calls", t_leaf_calls },
    { "win32.setjmp", t_setjmp },
    { "win32.memory_modules", t_memory_modules },
    { "win32.seh", t_seh },
    { "win32.seh_none", t_seh_none },
    B32T_END
};
