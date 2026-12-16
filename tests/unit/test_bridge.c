/*
 * The typed call bridge, the guest heap and the printf formatter: typed
 * host-to-guest calls in every convention, host callbacks the guest calls
 * (including through guest code that checks the stack is balanced),
 * variadic callbacks, and msvcrt's printf spellings.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "b32test.h"
#include "bridge32/bridge32.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

/* Guest functions, assembled with nasm (bits 32):
 *
 * 0x00 sum_dd: fld qword [esp+4]; fadd qword [esp+12]; ret            d(dd)
 * 0x09 inc64:  mov eax,[esp+4]; mov edx,[esp+8]; add eax,1; adc edx,0;
 *              ret 8                                                   l(l) stdcall
 * 0x1A big:    copy [esp+8..16] to the hidden pointer [esp+4]; ret    {12}(iii)
 * 0x33 small:  mov eax,[esp+4]; mov edx,[esp+8]; ret                  {8}(ii)
 * 0x3C sum3:   eax = [esp+4] + [esp+8] + [esp+12]; ret                i({12})
 * 0x49 fast:   eax = ecx + 10*edx + 100*[esp+4] + 1000*[esp+8]; ret 8 i(iiii) fastcall
 * 0x64 this:   eax = ecx + [esp+4]; ret 4                             i(pi) thiscall
 * 0x6D caller: push esi; mov esi,esp; push 4; push 3; mov edx,2;
 *              mov ecx,1; call [esp+16]; cmp esi,esp; je ok;
 *              mov eax,-1; ok: pop esi; ret                            i(p)
 * 0x8D fltret: fld dword [esp+4]; fmul dword [esp+4]; ret             f(f)
 */
static const uint8_t code[] = {
    0xDD, 0x44, 0x24, 0x04, 0xDC, 0x44, 0x24, 0x0C, 0xC3, 0x8B, 0x44, 0x24, 0x04, 0x8B, 0x54, 0x24,
    0x08, 0x83, 0xC0, 0x01, 0x83, 0xD2, 0x00, 0xC2, 0x08, 0x00, 0x8B, 0x44, 0x24, 0x04, 0x8B, 0x4C,
    0x24, 0x08, 0x89, 0x08, 0x8B, 0x4C, 0x24, 0x0C, 0x89, 0x48, 0x04, 0x8B, 0x4C, 0x24, 0x10, 0x89,
    0x48, 0x08, 0xC3, 0x8B, 0x44, 0x24, 0x04, 0x8B, 0x54, 0x24, 0x08, 0xC3, 0x8B, 0x44, 0x24, 0x04,
    0x03, 0x44, 0x24, 0x08, 0x03, 0x44, 0x24, 0x0C, 0xC3, 0x69, 0x44, 0x24, 0x08, 0xE8, 0x03, 0x00,
    0x00, 0x6B, 0xD2, 0x0A, 0x01, 0xD0, 0x01, 0xC8, 0x8B, 0x54, 0x24, 0x04, 0x6B, 0xD2, 0x64, 0x01,
    0xD0, 0xC2, 0x08, 0x00, 0x8B, 0x44, 0x24, 0x04, 0x01, 0xC8, 0xC2, 0x04, 0x00, 0x56, 0x89, 0xE6,
    0x6A, 0x04, 0x6A, 0x03, 0xBA, 0x02, 0x00, 0x00, 0x00, 0xB9, 0x01, 0x00, 0x00, 0x00, 0xFF, 0x54,
    0x24, 0x10, 0x39, 0xE6, 0x74, 0x05, 0xB8, 0xFF, 0xFF, 0xFF, 0xFF, 0x5E, 0xC3, 0xD9, 0x44, 0x24,
    0x04, 0xD8, 0x4C, 0x24, 0x04, 0xC3,
};
enum { F_SUM_DD = 0x00, F_INC64 = 0x09, F_BIG = 0x1A, F_SMALL = 0x33, F_SUM3 = 0x3C,
       F_FAST = 0x49, F_THIS = 0x64, F_CALLER = 0x6D, F_FLTRET = 0x8D };

typedef struct { b32_process *p; uint32_t code; } ctx;

static int setup(ctx *x)
{
    b32_mem *m;
    x->code = 0;
    x->p = b32_process_create(NULL);
    if (!x->p) return 0;
    m = b32_process_mem(x->p);
    x->code = b32_mem_find_free(m, 0x01000000u, 0x1000);
    if (!x->code || b32_mem_map(m, x->code, 0x1000, B32_PROT_RWX) != B32_OK) return 0;
    return b32_mem_write(m, x->code, code, sizeof code) == B32_OK;
}

static b32_val I(int32_t v) { b32_val r; memset(&r, 0, sizeof r); r.i = v; return r; }
static b32_val D(double v) { b32_val r; memset(&r, 0, sizeof r); r.d = v; return r; }

static void t_host_to_guest(void)
{
    ctx x;
    b32_val a[4], r;
    uint32_t esp;
    CHECK(setup(&x));
    esp = b32_cpu_get_reg(b32_process_cpu(x.p), B32_ESP);

    a[0] = D(1.25); a[1] = D(2.5);
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_SUM_DD, B32_CDECL, "d(dd)", a, &r, NULL), B32_EXIT_NONE);
    CHECK(r.d == 3.75);

    memset(a, 0, sizeof a);
    a[0].ul = 0x00000001FFFFFFFFull;
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_INC64, B32_STDCALL, "l(l)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.ul, 0x0000000200000000ull);

    {
        int32_t out[3] = { 0, 0, 0 };
        a[0] = I(7); a[1] = I(-8); a[2] = I(9);
        r.h = out;
        CHECK_EQ(b32_process_call_sig(x.p, x.code + F_BIG, B32_CDECL, "{12}(iii)", a, &r, NULL), B32_EXIT_NONE);
        CHECK(out[0] == 7 && out[1] == -8 && out[2] == 9);
    }
    {
        int32_t out[2] = { 0, 0 };
        a[0] = I(0x11); a[1] = I(0x22);
        r.h = out;
        CHECK_EQ(b32_process_call_sig(x.p, x.code + F_SMALL, B32_CDECL, "{8}(ii)", a, &r, NULL), B32_EXIT_NONE);
        CHECK(out[0] == 0x11 && out[1] == 0x22);
    }
    {
        int32_t in[3] = { 100, 20, 3 };
        memset(a, 0, sizeof a);
        a[0].h = in;
        CHECK_EQ(b32_process_call_sig(x.p, x.code + F_SUM3, B32_CDECL, "i({12})", a, &r, NULL), B32_EXIT_NONE);
        CHECK_EQ(r.i, 123);
    }
    a[0] = I(1); a[1] = I(2); a[2] = I(3); a[3] = I(4);
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_FAST, B32_FASTCALL, "i(iiii)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.i, 4321);
    a[0] = I(40); a[1] = I(2);
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_THIS, B32_THISCALL, "i(pi)", a, &r, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.i, 42);
    memset(a, 0, sizeof a);
    a[0].f = 1.5f;
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_FLTRET, B32_CDECL, "f(f)", a, &r, NULL), B32_EXIT_NONE);
    CHECK(r.f == 2.25f);
    /* the result was popped: the x87 stack is empty again */
    {
        uint8_t fx[512];
        b32_cpu_get_fxstate(b32_process_cpu(x.p), fx);
        CHECK_EQ(fx[4], 0);   /* abridged tag byte: all empty */
    }

    /* bad signatures are refused, varargs need the types spelled out */
    CHECK_EQ(b32_process_call_sig(x.p, x.code, B32_CDECL, "i(p.)", a, &r, NULL), B32_EXIT_HOST);
    CHECK_EQ(b32_process_call_sig(x.p, x.code, B32_CDECL, "i(x)", a, &r, NULL), B32_EXIT_HOST);
    CHECK_EQ(b32_process_call_sig(x.p, x.code, B32_CDECL, "i(i", a, &r, NULL), B32_EXIT_HOST);
    CHECK_EQ(b32_process_call_sig(x.p, x.code, B32_STDCALL, "i(i.)", a, &r, NULL), B32_EXIT_HOST);
    CHECK_EQ(b32_cpu_get_reg(b32_process_cpu(x.p), B32_ESP), esp);
    b32_process_destroy(x.p);
}

/* ---- guest-to-host ------------------------------------------------------- */

typedef struct { int calls; b32_val got[6]; } rec;

static void cb_fast(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    rec *r = (rec *)user;
    (void)p;
    r->calls++;
    ret->i = args[0].i + 10 * args[1].i + 100 * args[2].i + 1000 * args[3].i;
}

static void cb_mixed(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    rec *r = (rec *)user;
    (void)p;
    r->calls++;
    memcpy(r->got, args, 5 * sizeof *args);
    ret->d = args[0].d * 2 + args[1].f + args[2].i + (double)args[3].l;
}

static void cb_big(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    int32_t v[4], in[3] = { 0, 0, 0 };
    (void)user;
    b32_mem_read(b32_process_mem(p), args[0].p, in, 12);   /* struct argument: its guest copy */
    v[0] = in[0]; v[1] = in[1]; v[2] = in[2]; v[3] = args[1].i;
    memcpy(ret->h, v, 16);
}

static char last_text[256];

static void cb_printf(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    (void)user;
    ret->i = b32_format(p, last_text, sizeof last_text, args[0].p, args[1].p);
}

static void t_guest_to_host(void)
{
    ctx x;
    rec r;
    b32_val a[6], res;
    uint32_t cb;
    CHECK(setup(&x));
    memset(&r, 0, sizeof r);

    /* fastcall callback called by guest code that checks esp afterwards */
    cb = b32_process_host_callback(x.p, B32_FASTCALL, "i(iiii)", cb_fast, &r);
    CHECK(cb != 0);
    a[0] = I((int32_t)cb);
    CHECK_EQ(b32_process_call_sig(x.p, x.code + F_CALLER, B32_CDECL, "i(p)", a, &res, NULL), B32_EXIT_NONE);
    CHECK_EQ(res.i, 4321);
    CHECK_EQ(r.calls, 1);

    /* stdcall with every scalar type, double result through st(0) */
    cb = b32_process_host_callback(x.p, B32_STDCALL, "d(dfilc)", cb_mixed, &r);
    CHECK(cb != 0);
    memset(a, 0, sizeof a);
    a[0].d = 1.5; a[1].f = 0.25f; a[2].i = -3; a[3].l = 1000000000000ll; a[4].i = 0x1FF;
    CHECK_EQ(b32_process_call_sig(x.p, cb, B32_STDCALL, "d(dfilc)", a, &res, NULL), B32_EXIT_NONE);
    CHECK_EQ(r.calls, 2);
    CHECK(res.d == 3.0 + 0.25 - 3 + 1e12);
    CHECK_EQ(r.got[4].i, -1);          /* int8: 0x1FF narrows to -1 */

    /* struct argument and a 16-byte struct result through the hidden pointer */
    cb = b32_process_host_callback(x.p, B32_CDECL, "{16}({12}i)", cb_big, &r);
    {
        int32_t in[3] = { 1, 2, 3 }, out[4] = { 0, 0, 0, 0 };
        memset(a, 0, sizeof a);
        a[0].h = in; a[1].i = 4;
        res.h = out;
        CHECK_EQ(b32_process_call_sig(x.p, cb, B32_CDECL, "{16}({12}i)", a, &res, NULL), B32_EXIT_NONE);
        CHECK(out[0] == 1 && out[1] == 2 && out[2] == 3 && out[3] == 4);
    }

    /* a variadic host function formats guest arguments */
    cb = b32_process_host_callback(x.p, B32_CDECL, "i(p.)", cb_printf, NULL);
    {
        uint32_t fmt = b32_process_strdup(x.p, "%d-%s-%.2f-%I64d"), s = b32_process_strdup(x.p, "hi");
        memset(a, 0, sizeof a);
        a[0].p = fmt; a[1].i = 42; a[2].p = s; a[3].d = 2.5; a[4].l = -5000000000ll;
        CHECK_EQ(b32_process_call_sig(x.p, cb, B32_CDECL, "i(pipdl)", a, &res, NULL), B32_EXIT_NONE);
        CHECK(!strcmp(last_text, "42-hi-2.50--5000000000"));
        CHECK_EQ(res.i, (int)strlen("42-hi-2.50--5000000000"));
    }

    /* bad signatures */
    CHECK_EQ(b32_process_host_callback(x.p, B32_STDCALL, "i(p.)", cb_printf, NULL), 0);
    CHECK_EQ(b32_process_host_callback(x.p, B32_THISCALL, "i(d)", cb_printf, NULL), 0);
    CHECK_EQ(b32_process_host_callback(x.p, B32_CDECL, "i({0})", cb_printf, NULL), 0);
    CHECK_EQ(b32_process_add_import_sig(x.p, "x.dll", "f", B32_CDECL, "q()", cb_printf, NULL), B32_ERR_INVAL);
    b32_process_destroy(x.p);
}

/* ---- heap ------------------------------------------------------------------ */

/* A callback called with x87 work around it: the guest's x87 state may stay
 * in the host's across such a call, and whatever the callback does that
 * looks at it (a guest call of its own, reading the state) must see it.
 *
 * park(cb):  fld1; fld1; faddp; fstp st0; fldz; fld1; fcompp (clears C0, which
 *            the last call left set); push 7; call [esp+8]; add esp,4; push 9;
 *            call [esp+8]; add esp,4; faddp; sub esp,8; fstp qword [esp];
 *            push 11; call [esp+16]; add esp,4; fadd qword [esp];
 *            add esp,8; fldz; fcomp st1 (sets C0); ret                                           d(p)
 */
static const uint8_t park_code[] = {
    0xD9, 0xE8, 0xD9, 0xE8, 0xDE, 0xC1, 0xDD, 0xD8, 0xD9, 0xEE, 0xD9, 0xE8, 0xDE, 0xD9, 0x6A, 0x07,
    0xFF, 0x54, 0x24, 0x08, 0x83, 0xC4, 0x04, 0x6A, 0x09, 0xFF, 0x54, 0x24, 0x08, 0x83, 0xC4, 0x04,
    0xDE, 0xC1, 0x83, 0xEC, 0x08, 0xDD, 0x1C, 0x24, 0x6A, 0x0B, 0xFF, 0x54, 0x24, 0x10, 0x83, 0xC4,
    0x04, 0xDC, 0x04, 0x24, 0x83, 0xC4, 0x08, 0xD9, 0xEE, 0xD8, 0xD9, 0xC3,
};
enum { F_PARK = 0x100 };

typedef struct { ctx *x; int calls, bad; } park_rec;

static void cb_park(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    park_rec *r = (park_rec *)user;
    uint8_t fx[512];
    r->calls++;
    if (args[0].i == 7) {
        /* register stack empty: a guest call from here, then the state */
        b32_val a[2], res;
        memset(a, 0, sizeof a);
        a[0].d = 7.0; a[1].d = 0.5;
        if (r->calls & 1) {                        /* every other time the state first */
            b32_cpu_get_fxstate(b32_process_cpu(p), fx);
            if (fx[4] != 0 || (fx[3] & 0x01)) r->bad++;
        }
        if (b32_process_call_sig(p, r->x->code + F_SUM_DD, B32_CDECL, "d(dd)", a, &res, NULL) != B32_EXIT_NONE) r->bad++;
        if (res.d != 7.5) r->bad++;
        b32_cpu_get_fxstate(b32_process_cpu(p), fx);
        if (fx[4] != 0) r->bad++;                  /* every register empty */
        if (fx[3] & 0x01) r->bad++;                /* and C0 as the guest left it */
        ret->f = (float)res.d;
    } else if (args[0].i == 9) {
        /* one register in use: the first call's result */
        b32_cpu_get_fxstate(b32_process_cpu(p), fx);
        if (fx[4] == 0) r->bad++;
        ret->f = 9.5f;
    } else {
        ret->f = 11.25f;                           /* nothing but the result */
    }
}

static void t_callback_x87(void)
{
    ctx x;
    park_rec r;
    b32_val a[2], res;
    uint32_t cb;
    int i;
    CHECK(setup(&x));
    CHECK_EQ(b32_mem_write(b32_process_mem(x.p), x.code + F_PARK, park_code, sizeof park_code), B32_OK);
    r.x = &x; r.calls = 0; r.bad = 0;
    cb = b32_process_host_callback(x.p, B32_CDECL, "f(i)", cb_park, &r);
    CHECK(cb != 0);
    for (i = 0; i < 4; i++) {
        memset(a, 0, sizeof a);
        a[0] = I((int32_t)cb);
        res.d = 0;
        CHECK_EQ(b32_process_call_sig(x.p, x.code + F_PARK, B32_CDECL, "d(p)", a, &res, NULL), B32_EXIT_NONE);
        CHECK(res.d == 7.5 + 9.5 + 11.25);
    }
    CHECK_EQ(r.calls, 12);
    CHECK_EQ(r.bad, 0);
    b32_process_destroy(x.p);
}

static void t_heap(void)
{
    b32_process *p = b32_process_create(NULL);
    b32_mem *m;
    uint32_t a, b, c, big, d;
    CHECK(p != NULL);
    m = b32_process_mem(p);
    a = b32_process_malloc(p, 10);
    b = b32_process_malloc(p, 10);
    CHECK(a && b && a != b && !(a & 15) && !(b & 15));
    b32_mem_write(m, a, "abcdefghi", 10);
    b32_process_free(p, a);
    c = b32_process_malloc(p, 12);
    CHECK_EQ(c, a);                    /* same class: reused */
    b32_mem_write(m, c, "XXXXXXXXXXX", 12);
    b32_process_free(p, c);
    c = b32_process_calloc(p, 12);
    CHECK_EQ(c, a);
    {
        uint8_t z[12], zero[12];
        memset(zero, 0, sizeof zero);
        b32_mem_read(m, c, z, 12);
        CHECK(!memcmp(z, zero, 12));   /* calloc zeroes a reused block */
    }
    d = b32_process_realloc(p, c, 14);
    CHECK_EQ(d, c);                    /* fits in place */
    b32_mem_write(m, d, "0123456789abc", 14);
    d = b32_process_realloc(p, d, 5000);
    CHECK(d && d != c);
    CHECK(!strcmp(b32_process_str(p, d), "0123456789abc"));

    big = b32_process_malloc(p, 3u << 20);
    CHECK(big && !(big & 0xFFF));
    CHECK_EQ(b32_mem_query(m, big + (3u << 20) - 1), B32_PROT_RW);
    b32_process_free(p, big);
    CHECK_EQ(b32_mem_query(m, big), -1);   /* large blocks are unmapped */

    /* many blocks, freed in a scrambled order, then all reused */
    {
        uint32_t blk[500];
        int i, reused = 0;
        for (i = 0; i < 500; i++) blk[i] = b32_process_malloc(p, (uint32_t)(i % 37) * 24 + 1);
        for (i = 0; i < 500; i++) b32_process_free(p, blk[(i * 7) % 500]);
        for (i = 0; i < 500; i++) {
            uint32_t q = b32_process_malloc(p, (uint32_t)(i % 37) * 24 + 1), j;
            for (j = 0; j < 500; j++) if (blk[j] == q) { reused++; break; }
        }
        CHECK_EQ(reused, 500);
    }
    b32_process_free(p, 0x1234);       /* not a block: logged and ignored */
    CHECK(b32_process_str(p, 0) == NULL);
    b32_process_destroy(p);
}

/* ---- formatter ---------------------------------------------------------------- */

typedef struct { b32_process *p; uint32_t va; uint32_t at; } vbuf;

static void v32(vbuf *v, uint32_t x) { b32_mem_write(b32_process_mem(v->p), v->va + v->at, &x, 4); v->at += 4; }
static void v64(vbuf *v, uint64_t x) { b32_mem_write(b32_process_mem(v->p), v->va + v->at, &x, 8); v->at += 8; }
static void vd(vbuf *v, double d) { uint64_t x; memcpy(&x, &d, 8); v64(v, x); }

static int fmt_is(b32_process *p, const char *fmt, vbuf *v, const char *want)
{
    char out[256];
    uint32_t f = b32_process_strdup(p, fmt);
    int n = b32_format(p, out, sizeof out, f, v->va);
    b32_process_free(p, f);
    v->at = 0;
    if (strcmp(out, want) || n != (int)strlen(want)) {
        printf("    format \"%s\": got \"%s\" (%d), want \"%s\"\n", fmt, out, n, want);
        return 0;
    }
    return 1;
}

static void t_format(void)
{
    b32_process *p = b32_process_create(NULL);
    vbuf v;
    uint32_t s, w;
    static const uint16_t wide[] = { 'w', 'i', 0x263A, 'e', 0 };
    double inf = HUGE_VAL, qnan, ind;
    uint64_t bits;
    char small[4];
    CHECK(p != NULL);
    v.p = p;
    v.va = b32_process_malloc(p, 256);
    v.at = 0;
    s = b32_process_strdup(p, "text");
    w = b32_process_malloc(p, sizeof wide);
    b32_mem_write(b32_process_mem(p), w, wide, sizeof wide);
    bits = 0x7FF8000000000000ull; memcpy(&qnan, &bits, 8);
    bits = 0xFFF8000000000000ull; memcpy(&ind, &bits, 8);

    v32(&v, (uint32_t)-42); v32(&v, (uint32_t)-42); CHECK(fmt_is(p, "[%d|%05d]", &v, "[-42|-0042]"));
    v32(&v, 42); v32(&v, 42); v32(&v, 42); v32(&v, 42); v32(&v, 42);
    CHECK(fmt_is(p, "[%d|%5d|%-5d|%05d|%+d]", &v, "[42|   42|42   |00042|+42]"));
    v32(&v, 255); v32(&v, 255); v32(&v, 8); v32(&v, 0xFFFFFFFFu);
    CHECK(fmt_is(p, "%x %#X %o %u", &v, "ff 0XFF 10 4294967295"));
    v64(&v, 0x8000000000000000ull); v64(&v, 12345678901ull);
    CHECK(fmt_is(p, "%I64d %llu", &v, "-9223372036854775808 12345678901"));
    v32(&v, 0x12345); v32(&v, 0x1ABCD);
    CHECK(fmt_is(p, "%hd %hx", &v, "9029 abcd"));
    v32(&v, 0xBEEF);
    CHECK(fmt_is(p, "%p", &v, "0000BEEF"));
    v32(&v, s); v32(&v, s); v32(&v, s); v32(&v, 0); v32(&v, w); v32(&v, w);
    CHECK(fmt_is(p, "%s|%6s|%-6.2s|%s|%S|%ls", &v, "text|  text|te    |(null)|wi?e|wi?e"));
    v32(&v, 'A'); v32(&v, 7); v32(&v, 3);
    CHECK(fmt_is(p, "%c|%*d%%", &v, "A|      3%"));

    vd(&v, 1.5); vd(&v, -0.000123); vd(&v, 1e10); vd(&v, 100000.0); vd(&v, 0.0001);
    CHECK(fmt_is(p, "%f %e %g %g %G", &v, "1.500000 -1.230000e-004 1e+010 100000 0.0001"));
    vd(&v, 3.14159); vd(&v, 2.0); vd(&v, -2.5);
    CHECK(fmt_is(p, "%.2f|%08.3f|%+.1E", &v, "3.14|0002.000|-2.5E+000"));
    vd(&v, inf); vd(&v, -inf); vd(&v, qnan); vd(&v, ind);
    CHECK(fmt_is(p, "%f %f %f %f", &v, "1.#INF00 -1.#INF00 1.#QNAN0 -1.#IND00"));
    vd(&v, inf); vd(&v, inf); vd(&v, inf); vd(&v, inf); vd(&v, qnan);
    CHECK(fmt_is(p, "%.0f %.1f %.2f %.3f %g", &v, "1 1.$ 1.#J 1.#IO 1.#QNAN"));
    vd(&v, inf); vd(&v, inf);
    CHECK(fmt_is(p, "%e|%10.2f", &v, "1.#INF00e+000|      1.#J"));

    {
        /* %n stores the count; truncation still returns the full length */
        uint32_t cnt = b32_process_malloc(p, 4), got = 0, f = b32_process_strdup(p, "abcdef%n");
        v32(&v, cnt);
        CHECK_EQ(b32_format(p, small, sizeof small, f, v.va), 6);
        CHECK(!strcmp(small, "abc"));
        b32_mem_read(b32_process_mem(p), cnt, &got, 4);
        CHECK_EQ(got, 6);
        v.at = 0;
    }
    CHECK_EQ(b32_format(p, small, sizeof small, 0x10, v.va), -1);
    b32_process_destroy(p);
}

B32T_SUITE(b32t_bridge) = {
    { "bridge.host_to_guest", t_host_to_guest },
    { "bridge.guest_to_host", t_guest_to_host },
    { "bridge.callback_x87", t_callback_x87 },
    { "bridge.heap", t_heap },
    { "bridge.format", t_format },
    B32T_END
};
