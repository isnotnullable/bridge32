/*
 * The typed call bridge: signature strings, host-to-guest calls that pass
 * and return any of the signature types, and host functions the guest can
 * call (imports and callbacks) that get their arguments already decoded.
 *
 * Calling conventions follow 32-bit MSVC, which MinGW matches:
 *  - Arguments are pushed right to left, each taking a multiple of 4 bytes.
 *    8-bit and 16-bit values are widened; int64 and double take 8 bytes;
 *    a struct is copied in, padded to 4.
 *  - cdecl: the caller removes the arguments. stdcall: the callee does.
 *    thiscall: the first argument goes in ecx, the callee removes the rest.
 *    fastcall: the first two arguments of 4 bytes or less that are not
 *    floats or structs go in ecx and edx, the callee removes the rest.
 *    A variadic function is always cdecl.
 *  - Results: 32-bit and smaller in eax, int64 in edx:eax, float and double
 *    in st(0). A struct of 1, 2, 4 or 8 bytes comes back in eax or edx:eax;
 *    any other struct is written through a hidden pointer that the caller
 *    passes as the first stack argument, and the callee returns that
 *    pointer in eax (and pops it with the rest, when it is the one that
 *    pops).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "process.h"

#include <stdlib.h>

enum { T_VOID, T_I32, T_U32, T_I8, T_U8, T_I16, T_U16, T_I64, T_F32, T_F64, T_PTR, T_STRUCT };

typedef struct sig {
    uint8_t  cc;
    uint8_t  nargs;
    uint8_t  variadic;
    uint8_t  ret;
    uint8_t  sret;                        /* struct result through a hidden pointer */
    uint8_t  plain;                       /* every argument a 32-bit value on the stack, the result too or none */
    uint32_t ret_size;
    uint16_t stack_bytes;                 /* argument bytes on the stack, hidden pointer included */
    uint8_t  type[B32_SIG_MAX_ARGS];
    int8_t   reg[B32_SIG_MAX_ARGS];       /* B32_ECX or B32_EDX, or -1 for the stack */
    uint32_t size[B32_SIG_MAX_ARGS];      /* struct size */
    uint16_t off[B32_SIG_MAX_ARGS];       /* offset from the first stack argument */
} sig;

typedef struct b32_bridge {
    b32_process *p;
    sig s;
    b32_host_fn fn;
    void *user;
    struct b32_bridge *next;
} bridge;

/* ---- parsing ----------------------------------------------------------------- */

static int parse_type(const char **sp, uint8_t *t, uint32_t *size)
{
    const char *s = *sp;
    *size = 0;
    switch (*s++) {
    case 'v': *t = T_VOID; break;
    case 'i': *t = T_I32; *size = 4; break;
    case 'u': *t = T_U32; *size = 4; break;
    case 'c': *t = T_I8; *size = 4; break;
    case 'C': *t = T_U8; *size = 4; break;
    case 's': *t = T_I16; *size = 4; break;
    case 'S': *t = T_U16; *size = 4; break;
    case 'l': *t = T_I64; *size = 8; break;
    case 'f': *t = T_F32; *size = 4; break;
    case 'd': *t = T_F64; *size = 8; break;
    case 'p': *t = T_PTR; *size = 4; break;
    case '{': {
        uint32_t n = 0;
        if (*s < '0' || *s > '9') return 0;
        while (*s >= '0' && *s <= '9') {
            n = n * 10 + (uint32_t)(*s++ - '0');
            if (n > 0x100000u) return 0;
        }
        if (*s++ != '}' || !n) return 0;
        *t = T_STRUCT;
        *size = n;
        break;
    }
    default: return 0;
    }
    *sp = s;
    return 1;
}

static int small_struct(uint32_t n) { return n == 1 || n == 2 || n == 4 || n == 8; }

static int reg_ok(uint8_t t) { return t != T_I64 && t != T_F32 && t != T_F64 && t != T_STRUCT; }

static int parse_sig(const char *text, b32_callconv cc, sig *g)
{
    const char *s = text;
    uint32_t sz, cur, words;
    unsigned i, nreg = 0;
    memset(g, 0, sizeof *g);
    if (!text || (unsigned)cc > B32_CC_FASTCALL) return 0;
    g->cc = (uint8_t)cc;
    if (!parse_type(&s, &g->ret, &g->ret_size)) return 0;
    if (*s++ != '(') return 0;
    while (*s != ')') {
        if (*s == '.') {
            g->variadic = 1;
            s++;
            if (*s != ')') return 0;
            break;
        }
        if (g->nargs == B32_SIG_MAX_ARGS) return 0;
        if (!parse_type(&s, &g->type[g->nargs], &g->size[g->nargs])) return 0;
        if (g->type[g->nargs] == T_VOID) {
            /* "v()" and "i(v)" both mean no arguments */
            if (g->nargs || *s != ')') return 0;
            continue;
        }
        g->nargs++;
    }
    if (s[1]) return 0;
    if (g->variadic && cc != B32_CC_CDECL) return 0;
    g->sret = g->ret == T_STRUCT && !small_struct(g->ret_size);

    /* registers */
    for (i = 0; i < g->nargs; i++) g->reg[i] = -1;
    if (cc == B32_CC_THISCALL) {
        if (!g->nargs || !reg_ok(g->type[0])) return 0;
        g->reg[0] = B32_ECX;
    } else if (cc == B32_CC_FASTCALL) {
        for (i = 0; i < g->nargs && nreg < 2; i++)
            if (reg_ok(g->type[i])) g->reg[i] = (int8_t)(nreg++ ? B32_EDX : B32_ECX);
    }
    /* stack offsets */
    cur = g->sret ? 4 : 0;
    for (i = 0; i < g->nargs; i++) {
        if (g->reg[i] >= 0) continue;
        sz = g->type[i] == T_STRUCT ? g->size[i] : (g->type[i] == T_I64 || g->type[i] == T_F64 ? 8 : 4);
        words = (sz + 3) & ~3u;
        if (cur + words > 0xFFFFu) return 0;
        g->off[i] = (uint16_t)cur;
        cur += words;
    }
    g->stack_bytes = (uint16_t)cur;
    g->plain = !g->variadic && (g->ret == T_VOID || g->ret == T_I32 || g->ret == T_U32 || g->ret == T_PTR);
    for (i = 0; i < g->nargs; i++)
        if (g->reg[i] >= 0 || (g->type[i] != T_I32 && g->type[i] != T_U32 && g->type[i] != T_PTR)) g->plain = 0;
    return 1;
}

static uint16_t callee_pops(const sig *g) { return g->cc == B32_CC_CDECL ? 0 : g->stack_bytes; }

int b32_sig_check(const char *text, b32_callconv cc)
{
    sig g;
    return parse_sig(text, cc, &g);
}

/* ---- reading and writing values ---------------------------------------------- */

static float f32_of(uint32_t u) { float f; memcpy(&f, &u, 4); return f; }
static double f64_of(uint64_t u) { double d; memcpy(&d, &u, 8); return d; }
static uint32_t bits_f32(float f) { uint32_t u; memcpy(&u, &f, 4); return u; }
static uint64_t bits_f64(double d) { uint64_t u; memcpy(&u, &d, 8); return u; }

/* Writes the value in place: building it aside and copying it would read 8
 * bytes that were just written as 4, which stalls on every argument. */
static void load_scalar(uint8_t t, uint64_t raw, b32_val *v)
{
    memset(v, 0, sizeof *v);
    switch (t) {
    case T_I8:  v->i = (int8_t)raw; break;
    case T_U8:  v->u = (uint8_t)raw; break;
    case T_I16: v->i = (int16_t)raw; break;
    case T_U16: v->u = (uint16_t)raw; break;
    case T_I64: v->ul = raw; break;
    case T_F32: v->f = f32_of((uint32_t)raw); break;
    case T_F64: v->d = f64_of(raw); break;
    default:    v->u = (uint32_t)raw; break;
    }
}

/* The 32 or 64 bits a scalar occupies on the stack or in edx:eax. */
static uint64_t store_scalar(uint8_t t, const b32_val *v)
{
    switch (t) {
    case T_I8:  return (uint32_t)(int32_t)(int8_t)v->i;
    case T_U8:  return (uint8_t)v->u;
    case T_I16: return (uint32_t)(int32_t)(int16_t)v->i;
    case T_U16: return (uint16_t)v->u;
    case T_I64: return v->ul;
    case T_F32: return bits_f32(v->f);
    case T_F64: return bits_f64(v->d);
    default:    return v->u;
    }
}

static void push_st0(b32_cpu *c, double d)
{
    f80_env e;
    e.rc = F80_RN; e.pc = 64; e.exc = 0; e.fmt = 0;
    if (c->jit_x87_live == 2 || (c->jit_x87_live == 1 && c->jit_fdir)) {
        /* called from translated code that kept the guest's x87 registers
         * in the host's: it does the push itself */
        b32_f80 v = f80_from_double(&e, d);
        memcpy(c->jit_fret, &v.m, 8);
        memcpy(c->jit_fret + 8, &v.se, 2);
        c->jit_fret_set = 1;
        return;
    }
    b32_fpu_push80(c, f80_from_double(&e, d));
}

/* ---- guest-to-host ------------------------------------------------------------- */

#define SRET_LOCAL 256

static void dispatch(b32_cpu *c, void *user)
{
    bridge *b = (bridge *)user;
    const sig *g = &b->s;
    b32_val args[B32_SIG_MAX_ARGS + 1], ret;
    uint8_t local[SRET_LOCAL];
    uint8_t *buf = NULL;
    uint32_t base = c->r[B32_ESP] + c->seg_base[B32_SS] + 4, hidden = 0;
    unsigned i;
    /* the whole argument area at once when it is mapped (the usual case) */
    const uint8_t *sp = g->stack_bytes ? (const uint8_t *)b32_mem_host_ptr(c->mem, base, g->stack_bytes) : NULL;

    if (g->plain && (sp || !g->nargs)) {
        /* most calls: 32-bit values in a row on the stack */
        for (i = 0; i < g->nargs; i++) {
            uint32_t r32;
            memcpy(&r32, sp + 4 * i, 4);
            memset(&args[i], 0, sizeof args[i]);
            args[i].u = r32;
        }
        memset(&args[i], 0, sizeof args[0]);
        memset(&ret, 0, sizeof ret);
        b->fn(b->p, b->user, args, &ret);
        if (g->ret != T_VOID) c->r[B32_EAX] = ret.u;
        return;
    }

    for (i = 0; i < g->nargs; i++) {
        uint64_t raw = 0;
        size_t n = (g->type[i] == T_I64 || g->type[i] == T_F64) ? 8 : 4;
        if (g->reg[i] >= 0) raw = c->r[(int)g->reg[i]];
        else if (g->type[i] == T_STRUCT) { memset(&args[i], 0, sizeof args[i]); args[i].p = base + g->off[i]; continue; }
        else if (sp && n == 4) { uint32_t r32; memcpy(&r32, sp + g->off[i], 4); raw = r32; }
        else if (sp) memcpy(&raw, sp + g->off[i], 8);
        else b32_mem_read(c->mem, base + g->off[i], &raw, n);
        load_scalar(g->type[i], raw, &args[i]);
    }
    memset(&args[g->nargs], 0, sizeof args[0]);
    if (g->variadic) args[g->nargs].p = base + g->stack_bytes;

    memset(&ret, 0, sizeof ret);
    if (g->ret == T_STRUCT) {
        buf = g->ret_size <= SRET_LOCAL ? local : (uint8_t *)calloc(1, g->ret_size);
        if (!buf) { b32_proc_error(b->p, "out of host memory for a struct result"); b32_cpu_request_exit(c, B32_EXIT_HOST); return; }
        memset(buf, 0, g->ret_size <= SRET_LOCAL ? g->ret_size : 0);
        ret.h = buf;
        if (g->sret) b32_mem_read(c->mem, base, &hidden, 4);
    }

    b->fn(b->p, b->user, args, &ret);

    if (g->ret != T_VOID && g->ret != T_F32 && g->ret != T_F64 && g->ret != T_I64 && g->ret != T_STRUCT &&
        g->ret != T_I8 && g->ret != T_U8 && g->ret != T_I16 && g->ret != T_U16) {
        c->r[B32_EAX] = ret.u;                     /* the usual result, as above */
        return;
    }
    switch (g->ret) {
    case T_VOID: break;
    case T_F32: push_st0(c, ret.f); break;
    case T_F64: push_st0(c, ret.d); break;
    case T_I64: c->r[B32_EAX] = (uint32_t)ret.ul; c->r[B32_EDX] = (uint32_t)(ret.ul >> 32); break;
    case T_STRUCT:
        if (g->sret) {
            if (b32_mem_write(c->mem, hidden, buf, g->ret_size) != B32_OK)
                b32_proc_log(b->p, B32_LOG_WARN, "struct result pointer %08x is not writable", (unsigned)hidden);
            c->r[B32_EAX] = hidden;
        } else {
            uint32_t lo = 0, hi = 0;
            memcpy(&lo, buf, g->ret_size < 4 ? g->ret_size : 4);
            if (g->ret_size == 8) memcpy(&hi, buf + 4, 4);
            c->r[B32_EAX] = lo;
            if (g->ret_size == 8) c->r[B32_EDX] = hi;
        }
        if (buf != local) free(buf);
        break;
    default: c->r[B32_EAX] = (uint32_t)store_scalar(g->ret, &ret); break;
    }
}

typedef char b32_val_is_8_bytes[sizeof(b32_val) == 8 || sizeof(void *) != 8 ? 1 : -1];

void b32_bridge_direct(b32_process *p, int idx)
{
    struct b32_hle_entry *e = &p->cpu->hle[idx];
    const bridge *b = (const bridge *)e->user;
    if (e->fn != dispatch || !b->s.plain || sizeof(b32_val) != 8) return;
    e->dn = b->s.nargs;
    e->dvoid = b->s.ret == T_VOID;
    e->dp = b->p;
    e->duser = b->user;
    e->dfn = (void (*)(void *, void *, const void *, void *))b->fn;
}

static bridge *new_bridge(b32_process *p, b32_callconv cc, const char *text, b32_host_fn fn, void *user)
{
    bridge *b;
    if (!fn) return NULL;
    b = (bridge *)calloc(1, sizeof *b);
    if (!b) return NULL;
    if (!parse_sig(text, cc, &b->s)) {
        b32_proc_error(p, "bad signature \"%s\"", text ? text : "(null)");
        free(b);
        return NULL;
    }
    b->p = p;
    b->fn = fn;
    b->user = user;
    b->next = p->bridges;
    p->bridges = b;
    return b;
}

void b32_bridge_destroy(b32_process *p)
{
    while (p->bridges) {
        bridge *n = p->bridges->next;
        free(p->bridges);
        p->bridges = n;
    }
}

b32_status b32_process_add_import_sig(b32_process *p, const char *dll, const char *name, b32_callconv cc,
                                      const char *signature, b32_host_fn fn, void *user)
{
    bridge *b;
    b32_status st;
    if (!p || !dll || !name) return B32_ERR_INVAL;
    b = new_bridge(p, cc, signature, fn, user);
    if (!b) return B32_ERR_INVAL;
    st = b32_proc_add_import(p, dll, name, 0, dispatch, b, callee_pops(&b->s));
    if (st == B32_OK) b32_proc_last_import_park(p, 1);
    return st;
}

b32_status b32_process_add_import_ordinal_sig(b32_process *p, const char *dll, uint16_t ordinal, b32_callconv cc,
                                              const char *signature, b32_host_fn fn, void *user)
{
    bridge *b;
    b32_status st;
    if (!p || !dll) return B32_ERR_INVAL;
    b = new_bridge(p, cc, signature, fn, user);
    if (!b) return B32_ERR_INVAL;
    st = b32_proc_add_import(p, dll, NULL, ordinal, dispatch, b, callee_pops(&b->s));
    if (st == B32_OK) b32_proc_last_import_park(p, 1);
    return st;
}

uint32_t b32_process_make_callback(b32_process *p, b32_callconv cc, const char *signature,
                                   b32_host_fn fn, void *user)
{
    bridge *b;
    int idx;
    if (!p) return 0;
    b = new_bridge(p, cc, signature, fn, user);
    if (!b) return 0;
    idx = b32_cpu_add_hle(p->cpu, dispatch, b);
    if (idx < 0) return 0;
    p->cpu->hle[idx].park = 1;
    return b32_proc_new_thunk(p, idx, callee_pops(&b->s));
}

/* ---- host-to-guest --------------------------------------------------------------- */

b32_exit b32_process_call_sig(b32_process *p, uint32_t fn, b32_callconv cc, const char *signature,
                              const b32_val *args, b32_val *ret, b32_exit_info *info)
{
    b32_cpu *c;
    sig g;
    uint32_t saved_r[8], saved_eip, saved_flags, sp, argbase, retbuf = 0;
    b32_exit_info local;
    b32_exit r;
    unsigned i;

    memset(&local, 0, sizeof local);
    local.hle_index = -1;
    if (!parse_sig(signature, cc, &g) || g.variadic) {
        b32_proc_error(p, "bad signature for a guest call: \"%s\"%s", signature ? signature : "(null)",
                       g.variadic ? " (list the variadic arguments' types)" : "");
        local.reason = B32_EXIT_HOST;
        if (info) *info = local;
        return B32_EXIT_HOST;
    }

    b32_proc_enter(p);
    c = p->cpu;
    for (i = 0; i < 8; i++) saved_r[i] = c->r[i];
    saved_eip = c->eip;
    saved_flags = b32_cpu_get_eflags(c);

    sp = c->r[B32_ESP];
    if (g.sret) {
        sp = (sp - g.ret_size) & ~15u;
        retbuf = sp;
    }
    argbase = (sp - g.stack_bytes) & ~15u;
    sp = argbase - 4;

    {
        uint32_t ra = B32_SENTINEL_PAGE;
        int ok = b32_mem_write(p->mem, sp, &ra, 4) == B32_OK;
        if (g.sret) ok = ok && b32_mem_write(p->mem, argbase, &retbuf, 4) == B32_OK;
        for (i = 0; ok && i < g.nargs; i++) {
            if (g.reg[i] >= 0) { c->r[(int)g.reg[i]] = (uint32_t)store_scalar(g.type[i], &args[i]); continue; }
            if (g.type[i] == T_STRUCT) {
                ok = args[i].h && b32_mem_write(p->mem, argbase + g.off[i], args[i].h, g.size[i]) == B32_OK;
            } else {
                uint64_t raw = store_scalar(g.type[i], &args[i]);
                ok = b32_mem_write(p->mem, argbase + g.off[i], &raw,
                                   (g.type[i] == T_I64 || g.type[i] == T_F64) ? 8 : 4) == B32_OK;
            }
        }
        if (!ok) {
            for (i = 0; i < 8; i++) c->r[i] = saved_r[i];
            b32_proc_error(p, "could not write the arguments of a guest call to %08x", (unsigned)fn);
            local.reason = B32_EXIT_PAGE_FAULT;
            local.fault_addr = sp;
            local.write = 1;
            if (info) *info = local;
            b32_proc_leave(p);
            return B32_EXIT_PAGE_FAULT;
        }
    }
    c->r[B32_ESP] = sp;
    c->eip = fn;

    r = b32_proc_run_call(p, sp, &local);
    if (r == B32_EXIT_SENTINEL) {
        r = B32_EXIT_NONE;
        local.reason = B32_EXIT_NONE;
        if (ret) {
            switch (g.ret) {
            case T_VOID: break;
            case T_F32: ret->f = (float)f80_to_double(b32_fpu_pop80(c)); break;
            case T_F64: ret->d = f80_to_double(b32_fpu_pop80(c)); break;
            case T_I64: ret->ul = c->r[B32_EAX] | (uint64_t)c->r[B32_EDX] << 32; break;
            case T_STRUCT:
                if (!ret->h) break;
                if (g.sret) b32_mem_read(p->mem, retbuf, ret->h, g.ret_size);
                else {
                    uint8_t tmp[8];
                    memcpy(tmp, &c->r[B32_EAX], 4);
                    memcpy(tmp + 4, &c->r[B32_EDX], 4);
                    memcpy(ret->h, tmp, g.ret_size);
                }
                break;
            default: load_scalar(g.ret, c->r[B32_EAX], ret); break;
            }
        } else if (g.ret == T_F32 || g.ret == T_F64) {
            b32_fpu_pop80(c);       /* keep the x87 stack balanced */
        }
    } else if (!p->cur->exiting && !p->dying) {
        b32_proc_log(p, B32_LOG_ERROR, "call to %08x stopped: exit %d at eip %08x",
                     (unsigned)fn, (int)r, (unsigned)local.eip);
    }
    if (info) *info = local;

    for (i = 0; i < 8; i++) c->r[i] = saved_r[i];
    c->eip = saved_eip;
    b32_cpu_set_eflags(c, saved_flags);
    b32_proc_leave(p);
    return r;
}
