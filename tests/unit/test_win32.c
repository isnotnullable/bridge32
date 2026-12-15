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

B32T_SUITE(b32t_win32) = {
    { "win32.files", t_files },
    { "win32.strings", t_strings },
    { "win32.time", t_time },
    { "win32.fpcontrol", t_fpcontrol },
    { "win32.setjmp", t_setjmp },
    { "win32.memory_modules", t_memory_modules },
    B32T_END
};
