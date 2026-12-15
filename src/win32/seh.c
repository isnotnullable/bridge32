/*
 * Structured exception handling: guest faults and RaiseException are
 * dispatched to the handlers registered on the guest's fs:[0] chain, with
 * the EXCEPTION_RECORD and CONTEXT that 32-bit Windows passes; RtlUnwind
 * runs handlers in unwind mode; msvcrt's _except_handler3 (what MSVC's
 * __try/__except and __finally use with the DLL runtime) and its local and
 * global unwind helpers are built in. C++ throws raise the exception MSVC
 * uses; catching them needs the guest's own frame handler (the static CRT).
 *
 * Dispatch runs inside the guest: the handler is called with a return
 * address that comes back here, and a handler that never returns (an
 * __except block taking over) just carries on in the same run. So nothing
 * is left on the host's stack. Unwinding calls handlers that return, so it
 * calls them from the host.
 *
 * Handlers are only looked for below the innermost host-to-guest call: an
 * exception never travels through host frames. With none there, a fault
 * ends the run as it would without this layer.
 *
 * Written from Microsoft's documentation of the exception structures and
 * functions, and the published descriptions of the MSVC frame layout.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <string.h>

enum {
    EXC_NONCONTINUABLE = 1, EXC_UNWINDING = 2, EXC_EXIT_UNWIND = 4,
    DISP_CONTINUE_EXECUTION = 0, DISP_CONTINUE_SEARCH = 1,
    END_OF_CHAIN = 0xFFFFFFFFu,
    /* the dispatch frame below the faulting esp */
    DF_RET = 0, DF_REC_ARG = 4, DF_FRAME_ARG = 8, DF_CTX_ARG = 12, DF_DC_ARG = 16,
    DF_CUR = 24, DF_UEF_RET = 40, DF_UEF_ARG = 44, DF_PTRS = 48, DF_DC = 56,
    DF_REC = 64, DF_CTX = 144, DF_SIZE = 880,
    /* CONTEXT */
    CTX_FLAGS = 0x00, CTX_FLOAT = 0x1C, CTX_GS = 0x8C, CTX_FS = 0x90, CTX_ES = 0x94, CTX_DS = 0x98,
    CTX_EDI = 0x9C, CTX_ESI = 0xA0, CTX_EBX = 0xA4, CTX_EDX = 0xA8, CTX_ECX = 0xAC, CTX_EAX = 0xB0,
    CTX_EBP = 0xB4, CTX_EIP = 0xB8, CTX_CS = 0xBC, CTX_EFLAGS = 0xC0, CTX_ESP = 0xC4, CTX_SS = 0xC8,
    CTX_EXT = 0xCC, CTX_SIZE = 0x2CC,
    /* CONTEXT_i386 | CONTROL | INTEGER | SEGMENTS */
    CTX_FULL = 0x10007
};

#define STATUS_ACCESS_VIOLATION     0xC0000005u
#define STATUS_ILLEGAL_INSTRUCTION  0xC000001Du
#define STATUS_NONCONTINUABLE       0xC0000025u
#define STATUS_UNWIND               0xC0000027u
#define STATUS_INT_DIVIDE_BY_ZERO   0xC0000094u
#define STATUS_INTEGER_OVERFLOW     0xC0000095u
#define STATUS_BREAKPOINT           0x80000003u
#define STATUS_FLOAT_MULTIPLE_FAULTS 0xC00002B4u
#define CXX_EXCEPTION               0xE06D7363u

static b32_cpu *cpu_of(b32_win32 *w) { return w->p->cpu; }
static uint32_t chain_head(b32_win32 *w) { uint32_t v = 0; b32_mem_read(w->p->mem, w->p->cur->teb, &v, 4); return v; }
static void set_chain_head(b32_win32 *w, uint32_t v) { b32_mem_write(w->p->mem, w->p->cur->teb, &v, 4); }

/* A registration the guest may use: on the stack between the lowest
 * address the search started from and the innermost host call. */
static int frame_ok(b32_win32 *w, uint32_t reg, uint32_t low)
{
    return reg != END_OF_CHAIN && !(reg & 3) && reg >= low && (uint64_t)reg + 8 <= w->p->cur->call_floor;
}

static void put32(b32_win32 *w, uint32_t a, uint32_t v) { b32_mem_write(w->p->mem, a, &v, 4); }
static uint32_t get32(b32_win32 *w, uint32_t a) { uint32_t v = 0; b32_mem_read(w->p->mem, a, &v, 4); return v; }

/* The CPU's state as a CONTEXT at ctx, with the given eip and esp. */
static void save_context(b32_win32 *w, uint32_t ctx, uint32_t eip, uint32_t esp)
{
    b32_cpu *c = cpu_of(w);
    uint8_t buf[CTX_SIZE];
    uint32_t v;
#define PUT(off, val) do { v = (val); memcpy(buf + (off), &v, 4); } while (0)
    memset(buf, 0, sizeof buf);
    PUT(CTX_FLAGS, CTX_FULL);
    PUT(CTX_FLOAT + 0, 0xFFFF0000u | c->fpu.cw);
    PUT(CTX_FLOAT + 4, 0xFFFF0000u | c->fpu.sw | (uint32_t)(c->fpu.top & 7) << 11);
    PUT(CTX_EXT + 24, c->mxcsr);
    PUT(CTX_GS, 0); PUT(CTX_FS, 0x3B); PUT(CTX_ES, 0x23); PUT(CTX_DS, 0x23);
    PUT(CTX_EDI, c->r[B32_EDI]); PUT(CTX_ESI, c->r[B32_ESI]); PUT(CTX_EBX, c->r[B32_EBX]);
    PUT(CTX_EDX, c->r[B32_EDX]); PUT(CTX_ECX, c->r[B32_ECX]); PUT(CTX_EAX, c->r[B32_EAX]);
    PUT(CTX_EBP, c->r[B32_EBP]); PUT(CTX_EIP, eip); PUT(CTX_CS, 0x1B);
    PUT(CTX_EFLAGS, b32_cpu_get_eflags(c)); PUT(CTX_ESP, esp); PUT(CTX_SS, 0x23);
#undef PUT
    b32_mem_write(w->p->mem, ctx, buf, sizeof buf);
}

/* Puts the CPU in the state a CONTEXT describes (control and integer). */
static void load_context(b32_win32 *w, uint32_t ctx)
{
    b32_cpu *c = cpu_of(w);
    c->r[B32_EDI] = get32(w, ctx + CTX_EDI); c->r[B32_ESI] = get32(w, ctx + CTX_ESI);
    c->r[B32_EBX] = get32(w, ctx + CTX_EBX); c->r[B32_EDX] = get32(w, ctx + CTX_EDX);
    c->r[B32_ECX] = get32(w, ctx + CTX_ECX); c->r[B32_EAX] = get32(w, ctx + CTX_EAX);
    c->r[B32_EBP] = get32(w, ctx + CTX_EBP); c->r[B32_ESP] = get32(w, ctx + CTX_ESP);
    b32_cpu_set_eflags(c, get32(w, ctx + CTX_EFLAGS));
    c->eip = get32(w, ctx + CTX_EIP);
}

static void unhandled(b32_win32 *w, uint32_t df)
{
    uint32_t rec = df + DF_REC;
    b32_proc_error(w->p, "unhandled exception %08x at %08x", (unsigned)get32(w, rec), (unsigned)get32(w, rec + 12));
    load_context(w, df + DF_CTX);
    b32_cpu_request_exit(cpu_of(w), B32_EXIT_HOST);
}

/* Calls the handler of registration reg, returning to the dispatch thunk. */
static void call_handler(b32_win32 *w, uint32_t df, uint32_t reg)
{
    b32_cpu *c = cpu_of(w);
    put32(w, df + DF_RET, w->seh_dispatch_ret);
    put32(w, df + DF_REC_ARG, df + DF_REC);
    put32(w, df + DF_FRAME_ARG, reg);
    put32(w, df + DF_CTX_ARG, df + DF_CTX);
    put32(w, df + DF_DC_ARG, df + DF_DC);
    put32(w, df + DF_CUR, reg);
    c->r[B32_ESP] = df;
    c->eip = get32(w, reg + 4);
}

/* Nothing on the chain wants it: the unhandled-exception filter, if any. */
static void no_handler(b32_win32 *w, uint32_t df)
{
    b32_cpu *c = cpu_of(w);
    if (!w->uef) { unhandled(w, df); return; }
    put32(w, df + DF_PTRS, df + DF_REC);
    put32(w, df + DF_PTRS + 4, df + DF_CTX);
    put32(w, df + DF_UEF_RET, w->seh_uef_ret);
    put32(w, df + DF_UEF_ARG, df + DF_PTRS);
    c->r[B32_ESP] = df + DF_UEF_RET;
    c->eip = w->uef;
}

/*
 * Starts dispatching: builds the record and context below esp and calls
 * the first handler. Returns 0 (and changes nothing) when there is no
 * handler to call.
 */
static int raise_exception(b32_win32 *w, uint32_t code, uint32_t flags, uint32_t nparams,
                           const uint32_t *params, uint32_t addr, uint32_t eip, uint32_t esp)
{
    b32_cpu *c = cpu_of(w);
    uint32_t df, reg = chain_head(w), rec[20], i;
    if (!frame_ok(w, reg, c->r[B32_ESP]) && !w->uef) return 0;
    df = (c->r[B32_ESP] - DF_SIZE - 64) & ~15u;
    if (!w32_wr(w, df, DF_SIZE)) return 0;
    if (nparams > 15) nparams = 15;
    memset(rec, 0, sizeof rec);
    rec[0] = code; rec[1] = flags; rec[2] = 0; rec[3] = addr; rec[4] = nparams;
    for (i = 0; i < nparams; i++) rec[5 + i] = params[i];
    b32_mem_write(w->p->mem, df + DF_REC, rec, sizeof rec);
    save_context(w, df + DF_CTX, eip, esp);
    put32(w, df + DF_DC, 0);
    if (frame_ok(w, reg, c->r[B32_ESP])) call_handler(w, df, reg);
    else no_handler(w, df);
    return 1;
}

/* The dispatch thunk: a handler returned its disposition in eax. */
static void dispatch_ret(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t df = c->r[B32_ESP] - 4, rec = df + DF_REC, cur = get32(w, df + DF_CUR), next;
    if (c->r[B32_EAX] == DISP_CONTINUE_EXECUTION) {
        if (get32(w, rec + 4) & EXC_NONCONTINUABLE) {
            b32_proc_error(w->p, "a handler continued after noncontinuable exception %08x", (unsigned)get32(w, rec));
            b32_cpu_request_exit(c, B32_EXIT_HOST);
            return;
        }
        load_context(w, df + DF_CTX);
        return;
    }
    /* continue search (nested and collided exceptions are searched on too) */
    next = get32(w, cur);
    if (next > cur && frame_ok(w, next, cur)) call_handler(w, df, next);
    else no_handler(w, df);
}

/* The unhandled-exception filter returned. */
static void uef_ret(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t df = c->r[B32_ESP] - DF_PTRS;
    if (c->r[B32_EAX] == 0xFFFFFFFFu && !(get32(w, df + DF_REC + 4) & EXC_NONCONTINUABLE)) load_context(w, df + DF_CTX);
    else unhandled(w, df);
}

/* Guest faults during a host-to-guest call. */
static int on_fault(b32_process *p, const b32_exit_info *info)
{
    b32_win32 *w = p->win32;
    b32_cpu *c = p->cpu;
    uint32_t code, params[2] = { 0, 0 }, n = 0, eip = info->eip;
    switch (info->reason) {
    case B32_EXIT_PAGE_FAULT:
        code = STATUS_ACCESS_VIOLATION;
        params[0] = info->write ? 1 : info->exec ? 8 : 0;
        params[1] = info->fault_addr;
        n = 2;
        break;
    case B32_EXIT_DE: code = STATUS_INT_DIVIDE_BY_ZERO; break;
    case B32_EXIT_UD: code = STATUS_ILLEGAL_INSTRUCTION; break;
    case B32_EXIT_GP: code = STATUS_ACCESS_VIOLATION; params[1] = 0xFFFFFFFFu; n = 2; break;
    case B32_EXIT_INT:
        if (info->vector == 3) { code = STATUS_BREAKPOINT; eip -= 1; }
        else if (info->vector == 4) code = STATUS_INTEGER_OVERFLOW;
        else { code = STATUS_ACCESS_VIOLATION; params[1] = 0xFFFFFFFFu; n = 2; eip -= 2; }
        break;
    case B32_EXIT_FPU: {
        uint32_t pend = c->fpu.sw & ~c->fpu.cw & 0x3Fu;
        if (pend & 0x01) code = (c->fpu.sw & 0x40) ? 0xC0000092u : 0xC0000090u;
        else if (pend & 0x04) code = 0xC000008Eu;
        else if (pend & 0x08) code = 0xC0000091u;
        else if (pend & 0x10) code = 0xC0000093u;
        else if (pend & 0x02) code = 0xC000008Du;
        else code = 0xC000008Fu;
        break;
    }
    case B32_EXIT_SIMD: code = STATUS_FLOAT_MULTIPLE_FAULTS; break;
    default: return 0;
    }
    if (!raise_exception(w, code, 0, n, params, eip, eip, c->r[B32_ESP])) return 0;
    b32_proc_log(p, B32_LOG_INFO, "exception %08x at %08x goes to the guest's handlers", (unsigned)code, (unsigned)eip);
    return 1;
}

/* Raises from an import called by the guest: the context resumes at the
 * return address with the callee's arguments popped. */
static void raise_from_call(b32_win32 *w, uint32_t code, uint32_t flags, uint32_t nparams,
                            const uint32_t *params, uint32_t pop)
{
    b32_cpu *c = cpu_of(w);
    uint32_t esp = c->r[B32_ESP], ret = get32(w, esp);
    if (raise_exception(w, code, flags, nparams, params, ret, ret, esp + 4 + pop)) return;
    b32_proc_error(w->p, "the guest raised exception %08x and has no handler for it", (unsigned)code);
    b32_cpu_request_exit(c, B32_EXIT_HOST);
}

static void k_RaiseException(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t n = b32_hle_arg(c, 2), pa = b32_hle_arg(c, 3), params[15], i;
    if (n > 15) n = 15;
    for (i = 0; i < n; i++) params[i] = pa ? get32(w, pa + 4 * i) : 0;
    raise_from_call(w, b32_hle_arg(c, 0), b32_hle_arg(c, 1) & EXC_NONCONTINUABLE, pa ? n : 0, params, 16);
}

static void c_CxxThrowException(b32_cpu *c, void *u)
{
    uint32_t params[3];
    params[0] = 0x19930520u;
    params[1] = b32_hle_arg(c, 0);
    params[2] = b32_hle_arg(c, 1);
    raise_from_call((b32_win32 *)u, CXX_EXCEPTION, EXC_NONCONTINUABLE, 3, params, 8);
}

/* ---- unwinding -------------------------------------------------------------------- */

/* Calls guest code with ebp set and no arguments; returns 0 when the call
 * did not come back. */
static int call_with_ebp(b32_win32 *w, uint32_t fn, uint32_t ebp, uint32_t *eax)
{
    b32_cpu *c = cpu_of(w);
    uint32_t old = c->r[B32_EBP];
    b32_val r;
    b32_exit e;
    c->r[B32_EBP] = ebp;
    e = b32_process_call_sig(w->p, fn, B32_CDECL, "u()", NULL, &r, NULL);
    c->r[B32_EBP] = old;
    if (e != B32_EXIT_NONE) return 0;
    if (eax) *eax = r.u;
    return 1;
}

/*
 * Unwinds the chain down to target (0: all of it, within this call),
 * calling each handler in unwind mode, below scratch. rec may be 0.
 * Returns 0 after stopping the run.
 */
static int unwind_to(b32_win32 *w, uint32_t target, uint32_t rec_in, uint32_t eip, uint32_t esp)
{
    b32_cpu *c = cpu_of(w);
    uint32_t saved_esp = c->r[B32_ESP], df = (saved_esp - DF_SIZE - 64) & ~15u, rec[20], cur, low = saved_esp;
    int ok = 1;
    if (!w32_wr(w, df, DF_SIZE)) return 0;
    memset(rec, 0, sizeof rec);
    if (rec_in && w32_rd(w, rec_in, sizeof rec)) b32_mem_read(w->p->mem, rec_in, rec, sizeof rec);
    else rec[0] = STATUS_UNWIND;
    rec[1] |= EXC_UNWINDING | (target ? 0 : EXC_EXIT_UNWIND);
    b32_mem_write(w->p->mem, df + DF_REC, rec, sizeof rec);
    save_context(w, df + DF_CTX, eip, esp);
    c->r[B32_ESP] = df;
    for (cur = chain_head(w); cur != target && cur != END_OF_CHAIN; cur = chain_head(w)) {
        b32_val a[4], r;
        if (!frame_ok(w, cur, low) || (target && cur > target)) {
            if (!target) break;     /* an exit unwind stops at the host's frames */
            b32_proc_error(w->p, "unwind to %08x: frame %08x is not below it on this call's stack",
                           (unsigned)target, (unsigned)cur);
            b32_cpu_request_exit(c, B32_EXIT_HOST);
            ok = 0;
            break;
        }
        a[0].u = df + DF_REC; a[1].u = cur; a[2].u = df + DF_CTX; a[3].u = df + DF_DC;
        if (b32_process_call_sig(w->p, get32(w, cur + 4), B32_CDECL, "u(pppp)", a, &r, NULL) != B32_EXIT_NONE) {
            b32_cpu_request_exit(c, B32_EXIT_HOST);
            ok = 0;
            break;
        }
        set_chain_head(w, get32(w, cur));
        low = cur;
    }
    c->r[B32_ESP] = saved_esp;
    return ok;
}

/* RtlUnwind(TargetFrame, TargetIp, ExceptionRecord, ReturnValue), stdcall */
static void k_RtlUnwind(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t esp = c->r[B32_ESP], ret = get32(w, esp), target = b32_hle_arg(c, 0), ip = b32_hle_arg(c, 1);
    uint32_t rec = b32_hle_arg(c, 2), value = b32_hle_arg(c, 3);
    if (!unwind_to(w, target, rec, ip ? ip : ret, esp + 20)) return;
    c->r[B32_ESP] = esp + 20;
    c->r[B32_EAX] = value;
    c->eip = ip ? ip : ret;
}

/*
 * MSVC's frame for _except_handler3, as offsets from the registration:
 * -8 saved esp, -4 EXCEPTION_POINTERS *, 0 next, 4 handler, 8 scope table,
 * 12 try level, 16 the function's ebp. Scope table entries are 12 bytes:
 * enclosing level, filter (0 for a __finally), handler or __finally body.
 */
static int local_unwind(b32_win32 *w, uint32_t frame, uint32_t stop)
{
    uint32_t table = get32(w, frame + 8), level = get32(w, frame + 12);
    while (level != END_OF_CHAIN && level != stop) {
        uint32_t e = table + 12 * level, prev = get32(w, e), body = get32(w, e + 8);
        int was = w->p->cur->seh_abnormal;
        put32(w, frame + 12, prev);
        if (!get32(w, e + 4)) {
            int ok;
            w->p->cur->seh_abnormal = 1;
            ok = call_with_ebp(w, body, frame + 16, NULL);
            w->p->cur->seh_abnormal = was;
            if (!ok) { b32_cpu_request_exit(cpu_of(w), B32_EXIT_HOST); return 0; }
        }
        level = prev;
    }
    return 1;
}

static void c_except_handler3(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t rec = b32_hle_arg(c, 0), frame = b32_hle_arg(c, 1), ctx = b32_hle_arg(c, 2);
    uint32_t table = get32(w, frame + 8), level = get32(w, frame + 12), ptrs, saved_esp = c->r[B32_ESP];
    c->r[B32_EAX] = DISP_CONTINUE_SEARCH;
    if (get32(w, rec + 4) & (EXC_UNWINDING | EXC_EXIT_UNWIND)) {
        local_unwind(w, frame, END_OF_CHAIN);
        c->r[B32_EAX] = DISP_CONTINUE_SEARCH;
        return;
    }
    /* EXCEPTION_POINTERS for GetExceptionInformation, below our caller */
    ptrs = (saved_esp - 16) & ~15u;
    put32(w, ptrs, rec);
    put32(w, ptrs + 4, ctx);
    put32(w, frame - 4, ptrs);
    c->r[B32_ESP] = ptrs - 16;
    while (level != END_OF_CHAIN) {
        uint32_t e = table + 12 * level, filter = get32(w, e + 4), verdict;
        if (filter) {
            if (!call_with_ebp(w, filter, frame + 16, &verdict)) { b32_cpu_request_exit(c, B32_EXIT_HOST); return; }
            if ((int32_t)verdict < 0) { c->r[B32_ESP] = saved_esp; c->r[B32_EAX] = DISP_CONTINUE_EXECUTION; return; }
            if (verdict > 0) {
                /* EXCEPTION_EXECUTE_HANDLER: unwind everything above this
                 * frame, then the inner levels of this one, then run the
                 * __except block, which resets esp itself */
                if (!unwind_to(w, frame, rec, 0, saved_esp)) return;
                if (!local_unwind(w, frame, level)) return;
                put32(w, frame + 12, get32(w, e));
                c->r[B32_EBP] = frame + 16;
                c->eip = get32(w, e + 8);
                return;
            }
        }
        level = get32(w, e);
    }
    c->r[B32_ESP] = saved_esp;
}

/* _local_unwind2(frame, stop_level), cdecl */
static void c_local_unwind2(b32_cpu *c, void *u)
{
    local_unwind((b32_win32 *)u, b32_hle_arg(c, 0), b32_hle_arg(c, 1));
}

/* _global_unwind2(frame), cdecl: unwinds the frames above it */
static void c_global_unwind2(b32_cpu *c, void *u)
{
    b32_win32 *w = (b32_win32 *)u;
    uint32_t esp = c->r[B32_ESP];
    unwind_to(w, b32_hle_arg(c, 0), 0, get32(w, esp), esp + 4);
}

static void c_abnormal_termination(b32_cpu *c, void *u)
{
    c->r[B32_EAX] = (uint32_t)((b32_win32 *)u)->p->cur->seh_abnormal;
}

static const w32_raw k_raw[] = {
    { "RaiseException", k_RaiseException },
    { "RtlUnwind", k_RtlUnwind },
};
static const w32_raw c_raw[] = {
    { "_CxxThrowException", c_CxxThrowException },
    { "_except_handler3", c_except_handler3 },
    { "_local_unwind2", c_local_unwind2 },
    { "_global_unwind2", c_global_unwind2 },
    { "_abnormal_termination", c_abnormal_termination },
};

void w32_seh_init(b32_win32 *w)
{
    static const char *const crts[] = { "msvcrt", "msvcrtd", "msvcr70", "msvcr71", "crtdll" };
    size_t i;
    w->seh_dispatch_ret = b32_proc_new_thunk(w->p, b32_cpu_add_hle(w->p->cpu, dispatch_ret, w), 0);
    w->seh_uef_ret = b32_proc_new_thunk(w->p, b32_cpu_add_hle(w->p->cpu, uef_ret, w), 0);
    w->p->fault_hook = on_fault;
    /* RaiseException, RtlUnwind and _CxxThrowException are stdcall but
     * never return through their thunk: they set esp and eip themselves */
    w32_register_raw(w, "kernel32", k_raw, 2);
    w32_register_raw(w, "ntdll", k_raw + 1, 1);
    for (i = 0; i < sizeof crts / sizeof crts[0]; i++)
        w32_register_raw(w, crts[i], c_raw, sizeof c_raw / sizeof c_raw[0]);
}
