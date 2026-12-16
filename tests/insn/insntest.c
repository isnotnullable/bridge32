/*
 * b32_insntest: replays hardware instruction vectors through the emulator.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Usage: b32_insntest [-v] [-soft] [-run | -jit] [-max-fail N] [-only SUBSTRING] FILE...
 * Each line of a vector file (written by b32_refgen) holds one instruction,
 * the input state and the state the real CPU produced. This program sets the
 * same state up in guest memory, executes the instruction with
 * b32_cpu_step, and compares registers, eip, the defined status flags, DF,
 * the data window, the live part of the stack window and any fault.
 * -run executes it with b32_cpu_run instead, as the first instruction of a
 * block that a hlt ends, using the interpreter; -jit does the same with the
 * JIT, so the translated form of every instruction is checked as well.
 */
#if !defined(_WIN32)
#  define _POSIX_C_SOURCE 200112L   /* setenv */
#endif
#include "bridge32/bridge32.h"
#include "spec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 8192
#include <math.h>

typedef struct {
    char name[64];
    uint8_t insn[16];
    int len;
    uint32_t in_regs[8], in_flags;
    uint8_t in_data[SPEC_DATA_WIN], in_stack[SPEC_STACK_WIN];
    uint32_t out_regs[8], out_flags, out_eip;
    uint8_t out_data[SPEC_DATA_WIN], out_stack[SPEC_STACK_WIN];
    uint32_t flagmask, regmask;
    char fault[8];
    int fp, have_fx_out;
    uint8_t fx_in[SPEC_FX_SIZE], fx_out[SPEC_FX_SIZE];
    uint16_t fswmask;
    int fpcmp;
} vec;

static int unhex(const char *s, uint8_t *out, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) {
        unsigned v;
        if (sscanf(s + 2 * i, "%2x", &v) != 1) return 0;
        out[i] = (uint8_t)v;
    }
    return 1;
}

/* Splits on '|'. Returns the number of fields. */
static int split(char *line, char **f, int max)
{
    int n = 0;
    char *p = line;
    f[n++] = p;
    while (*p && n < max) {
        if (*p == '|') { *p = 0; f[n++] = p + 1; }
        p++;
    }
    return n;
}

static int parse(char *line, vec *v)
{
    char *f[16];
    int n, i;
    char *p;
    size_t L = strlen(line);
    while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
    if (L == 0 || line[0] == '#') return 0;
    n = split(line, f, 16);
    if (n != 11 && n != 15) return -1;
    memset(v, 0, sizeof *v);
    snprintf(v->name, sizeof v->name, "%s", f[0]);
    v->len = (int)(strlen(f[1]) / 2);
    if (v->len < 1 || v->len > 15 || !unhex(f[1], v->insn, (size_t)v->len)) return -1;
    p = f[2];
    for (i = 0; i < 8; i++) v->in_regs[i] = (uint32_t)strtoul(p, &p, 16);
    v->in_flags = (uint32_t)strtoul(p, &p, 16);
    if (!unhex(f[3], v->in_data, SPEC_DATA_WIN) || !unhex(f[4], v->in_stack, SPEC_STACK_WIN)) return -1;
    p = f[5];
    for (i = 0; i < 8; i++) v->out_regs[i] = (uint32_t)strtoul(p, &p, 16);
    v->out_flags = (uint32_t)strtoul(p, &p, 16);
    v->out_eip = (uint32_t)strtoul(p, &p, 16);
    if (f[6][0] == '=') memcpy(v->out_data, v->in_data, SPEC_DATA_WIN);
    else if (!unhex(f[6], v->out_data, SPEC_DATA_WIN)) return -1;
    if (f[7][0] == '=') memcpy(v->out_stack, v->in_stack, SPEC_STACK_WIN);
    else if (!unhex(f[7], v->out_stack, SPEC_STACK_WIN)) return -1;
    v->flagmask = (uint32_t)strtoul(f[8], NULL, 16);
    v->regmask = (uint32_t)strtoul(f[9], NULL, 16);
    snprintf(v->fault, sizeof v->fault, "%s", f[10]);
    if (n == 15) {
        v->fp = 1;
        if (!unhex(f[11], v->fx_in, SPEC_FX_SIZE)) return -1;
        v->have_fx_out = f[12][0] != '?';
        if (v->have_fx_out && !unhex(f[12], v->fx_out, SPEC_FX_SIZE)) return -1;
        v->fswmask = (uint16_t)strtoul(f[13], NULL, 16);
        v->fpcmp = atoi(f[14]);
    } else {
        spec_fx_default(v->fx_in);
    }
    return 1;
}

static unsigned le16(const uint8_t *p) { return (unsigned)p[0] | (unsigned)p[1] << 8; }

/* An x87 register as a double (precision beyond 53 bits is dropped). */
static double x80_to_double(const uint8_t *p)
{
    uint64_t m = 0;
    unsigned se = le16(p + 8), e = se & 0x7FFF;
    int i;
    double d;
    for (i = 7; i >= 0; i--) m = m << 8 | p[i];
    if (e == 0x7FFF) return (m << 1) ? NAN : (se & 0x8000 ? -INFINITY : INFINITY);
    d = ldexp((double)m, (int)e - 16383 - 63 + (e == 0));
    return se & 0x8000 ? -d : d;
}

static int close_enough(const uint8_t *a, const uint8_t *b)
{
    double x = x80_to_double(a), y = x80_to_double(b);
    if (memcmp(a, b, 10) == 0) return 1;
    if (x != x || y != y) return 0;
    if (x == y) return 1;
    return fabs(x - y) <= fabs(x) * ldexp(1.0, -50);
}

/* XMM registers as single-precision lanes, each equal or within a relative
 * 2^-11 (rcpps and rsqrtps are approximations that differ between CPUs). */
static int xmm_close(const uint8_t *a, const uint8_t *b)
{
    int i;
    for (i = 0; i < 128; i += 4) {
        float x, y;
        if (memcmp(a + i, b + i, 4) == 0) continue;
        memcpy(&x, a + i, 4);
        memcpy(&y, b + i, 4);
        if (x != x || y != y || isinf(x) || isinf(y)) return 0;
        if ((x < 0) != (y < 0) || fabs((double)x - (double)y) > fabs((double)y) * ldexp(1.0, -11)) return 0;
    }
    return 1;
}

/* Compares the x87/SSE state. Returns 1 on match. */
static int compare_fx(const vec *v, const uint8_t *got, int report)
{
    const uint8_t *want = v->fx_out;
    int ok = 1, i;
    unsigned top, tags;
    if (!v->have_fx_out) return 1;
    if (report) {
        const uint8_t *in = v->fx_in;
        unsigned itop = (le16(in + 2) >> 11) & 7;
        printf("    fx in: fcw %04x fsw %04x tags %02x mxcsr %04x\n", le16(in), le16(in + 2), in[4], le16(in + 24));
        for (i = 0; i < 8; i++) {
            const uint8_t *r = in + 32 + 16 * i;
            int k;
            if (!((in[4] >> ((itop + (unsigned)i) & 7)) & 1)) continue;
            printf("      st%d ", i);
            for (k = 9; k >= 0; k--) printf("%02x%s", r[k], k == 8 ? ":" : "");
            printf("\n");
        }
    }
    if (le16(got) != le16(want)) {
        ok = 0;
        if (report) printf("    fcw: want %04x got %04x\n", le16(want), le16(got));
    }
    if ((le16(got + 2) ^ le16(want + 2)) & v->fswmask) {
        ok = 0;
        if (report) printf("    fsw (mask %04x): want %04x got %04x\n", v->fswmask,
                           le16(want + 2) & v->fswmask, le16(got + 2) & v->fswmask);
    }
    if (got[4] != want[4]) {
        ok = 0;
        if (report) printf("    tags: want %02x got %02x\n", want[4], got[4]);
    }
    if (memcmp(got + 24, want + 24, 4) != 0) {
        ok = 0;
        if (report) printf("    mxcsr: want %08x got %08x\n", le16(want + 24) | le16(want + 26) << 16,
                           le16(got + 24) | le16(got + 26) << 16);
    }
    top = (le16(want + 2) >> 11) & 7;
    tags = want[4];
    for (i = 0; i < 8; i++) {
        const uint8_t *w = want + 32 + 16 * i, *g = got + 32 + 16 * i;
        int same;
        if (!((tags >> ((top + (unsigned)i) & 7)) & 1)) continue;     /* empty: contents don't matter */
        same = (v->fpcmp & SPEC_FP_TOL) && i < 2 ? close_enough(w, g) : memcmp(w, g, 10) == 0;
        if (!same) {
            int k;
            ok = 0;
            if (report) {
                printf("    st%d: want ", i);
                for (k = 9; k >= 0; k--) printf("%02x%s", w[k], k == 8 ? ":" : "");
                printf(" got ");
                for (k = 9; k >= 0; k--) printf("%02x%s", g[k], k == 8 ? ":" : "");
                printf("\n");
            }
        }
    }
    if (v->fpcmp & SPEC_FP_TOL_PS ? !xmm_close(got + 160, want + 160) : memcmp(got + 160, want + 160, 128) != 0) {
        ok = 0;
        if (report) {
            int r, k;
            for (r = 0; r < 8; r++) {
                const uint8_t *w = want + 160 + 16 * r, *g = got + 160 + 16 * r, *x = v->fx_in + 160 + 16 * r;
                if (!memcmp(w, g, 16)) continue;
                printf("    xmm%d: in ", r);
                for (k = 15; k >= 0; k--) printf("%02x%s", x[k], k % 4 == 0 && k ? "_" : "");
                printf("\n          want ");
                for (k = 15; k >= 0; k--) printf("%02x%s", w[k], k % 4 == 0 && k ? "_" : "");
                printf("\n          got  ");
                for (k = 15; k >= 0; k--) printf("%02x%s", g[k], k % 4 == 0 && k ? "_" : "");
                printf("\n");
            }
        }
    }
    return ok;
}

static const char *exit_fault(b32_exit e)
{
    switch (e) {
    case B32_EXIT_BUDGET: return "-";
    case B32_EXIT_DE: return "DE";
    case B32_EXIT_UD: return "UD";
    case B32_EXIT_GP: case B32_EXIT_PAGE_FAULT: return "GP";
    case B32_EXIT_INT: return "TRAP";
    case B32_EXIT_FPU: case B32_EXIT_SIMD: return "MF";
    default: return "OTHER";
    }
}

static const char *regname[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };

typedef struct { b32_mem *mem; b32_cpu *cpu; int run; } emu;

/* Returns 1 on match. Prints the differences when `report` is set. */
static int run_vec(emu *e, const vec *v, int report)
{
    b32_cpu *c = e->cpu;
    b32_exit_info info;
    uint8_t code[48], data[SPEC_DATA_WIN], stack[SPEC_STACK_WIN];
    uint32_t got_regs[8], got_flags, got_eip, sp;
    const char *got_fault;
    int ok = 1, i;

    memset(code, e->run ? 0xF4 : 0xCC, sizeof code);   /* hlt ends the block in -run */
    memcpy(code, v->insn, (size_t)v->len);
    b32_mem_write(e->mem, SPEC_INSN_ADDR, code, sizeof code);
    b32_mem_write(e->mem, SPEC_DATA_LO, v->in_data, SPEC_DATA_WIN);
    b32_mem_write(e->mem, SPEC_STACK_LO, v->in_stack, SPEC_STACK_WIN);
    b32_cpu_reset(c);
    for (i = 0; i < 8; i++) b32_cpu_set_reg(c, (b32_reg)i, v->in_regs[i]);
    b32_cpu_set_eflags(c, v->in_flags);
    b32_cpu_set_eip(c, SPEC_INSN_ADDR);
    {
        uint8_t fx[512];
        memset(fx, 0, sizeof fx);
        memcpy(fx, v->fx_in, SPEC_FX_SIZE);
        b32_cpu_set_fxstate(c, fx);
    }

    if (e->run) b32_cpu_run(c, 1, &info);
    else b32_cpu_step(c, &info);

    for (i = 0; i < 8; i++) got_regs[i] = b32_cpu_get_reg(c, (b32_reg)i);
    got_flags = b32_cpu_get_eflags(c);
    got_eip = b32_cpu_get_eip(c);
    if (e->run && info.reason == B32_EXIT_HLT && got_eip == SPEC_INSN_ADDR + (uint32_t)v->len)
        info.reason = B32_EXIT_BUDGET;   /* reached the hlt after the instruction */
    got_fault = exit_fault(info.reason);
    b32_mem_read(e->mem, SPEC_DATA_LO, data, SPEC_DATA_WIN);
    b32_mem_read(e->mem, SPEC_STACK_LO, stack, SPEC_STACK_WIN);

    if (v->fp) {
        uint8_t fx[512];
        b32_cpu_get_fxstate(c, fx);
        if (!compare_fx(v, fx, report)) ok = 0;
    }
    if (strcmp(got_fault, v->fault) != 0) {
        ok = 0;
        if (report) printf("    fault: want %s got %s\n", v->fault, got_fault);
    }
    for (i = 0; i < 8; i++) {
        if (!((v->regmask >> i) & 1)) continue;
        if (got_regs[i] != v->out_regs[i]) {
            ok = 0;
            if (report) printf("    %s: want %08x got %08x\n", regname[i], (unsigned)v->out_regs[i], (unsigned)got_regs[i]);
        }
    }
    if (got_eip != v->out_eip) {
        ok = 0;
        if (report) printf("    eip: want %08x got %08x\n", (unsigned)v->out_eip, (unsigned)got_eip);
    }
    {
        uint32_t m = v->flagmask | B32_FLAG_DF;
        if ((got_flags & m) != (v->out_flags & m)) {
            ok = 0;
            if (report) printf("    eflags (mask %03x): want %08x got %08x\n",
                               (unsigned)m, (unsigned)(v->out_flags & m), (unsigned)(got_flags & m));
        }
    }
    if (memcmp(data, v->out_data, SPEC_DATA_WIN) != 0) {
        ok = 0;
        if (report) {
            printf("    data window differs at:");
            for (i = 0; i < (int)SPEC_DATA_WIN; i++)
                if (data[i] != v->out_data[i]) printf(" +%d(want %02x got %02x)", i, v->out_data[i], data[i]);
            printf("\n");
        }
    }
    /* Stack bytes below the final esp are dead and the OS may have used
     * them while delivering the trap, so only the live part is compared. */
    sp = v->out_regs[4];
    for (i = 0; i < (int)SPEC_STACK_WIN; i++) {
        uint32_t a = SPEC_STACK_LO + (uint32_t)i;
        if (a < sp) continue;
        if (stack[i] != v->out_stack[i]) {
            ok = 0;
            if (report) printf("    stack %08x: want %02x got %02x\n", (unsigned)a, v->out_stack[i], stack[i]);
        }
    }
    return ok;
}

static void print_case(const vec *v)
{
    int i;
    printf("  FAIL %s  bytes", v->name);
    for (i = 0; i < v->len; i++) printf(" %02x", v->insn[i]);
    printf("\n    in:");
    for (i = 0; i < 8; i++) printf(" %s=%08x", regname[i], (unsigned)v->in_regs[i]);
    printf(" eflags=%08x\n", (unsigned)v->in_flags);
}

int main(int argc, char **argv)
{
    emu e;
    int verbose = 0, max_fail = 20, i, files = 0;
    const char *only = NULL;
    long total = 0, failed = 0, shown = 0;
    static char line[LINE_MAX_LEN];

    /* One instruction at a time: with -jit, a run of budget 1 must come
     * back after the block of the one instruction, where the JIT would
     * otherwise go on with the code a jump leads to. */
#if defined(_WIN32)
    _putenv_s("BRIDGE32_JIT_UNITS", "0");
#else
    setenv("BRIDGE32_JIT_UNITS", "0", 1);
#endif

    e.mem = b32_mem_create();
    if (!e.mem) { fprintf(stderr, "cannot reserve guest memory\n"); return 1; }
    if (b32_mem_map(e.mem, SPEC_REGION, SPEC_REGION_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(e.mem, SPEC_CODE, SPEC_CODE_SIZE, B32_PROT_RWX) != B32_OK) {
        fprintf(stderr, "cannot map the test region\n");
        return 1;
    }
    e.cpu = b32_cpu_create(e.mem);
    e.run = 0;
    b32_cpu_set_jit(e.cpu, 0);

    for (i = 1; i < argc; i++) {
        FILE *f;
        long lineno = 0;
        if (!strcmp(argv[i], "-v")) { verbose = 1; continue; }
        if (!strcmp(argv[i], "-soft")) { b32_cpu_set_soft_fp(e.cpu, 1); continue; }
        if (!strcmp(argv[i], "-run")) { e.run = 1; b32_cpu_set_jit(e.cpu, 0); continue; }
        if (!strcmp(argv[i], "-jit")) {
            e.run = 1;
            if (!b32_cpu_set_jit(e.cpu, 1)) { printf("no JIT on this host; -jit runs the interpreter\n"); }
            continue;
        }
        if (!strcmp(argv[i], "-max-fail") && i + 1 < argc) { max_fail = atoi(argv[++i]); continue; }
        if (!strcmp(argv[i], "-only") && i + 1 < argc) { only = argv[++i]; continue; }
        f = fopen(argv[i], "r");
        if (!f) { perror(argv[i]); return 1; }
        files++;
        while (fgets(line, sizeof line, f)) {
            vec v;
            int r;
            lineno++;
            r = parse(line, &v);
            if (r == 0) continue;
            if (r < 0) { fprintf(stderr, "%s:%ld: malformed line\n", argv[i], lineno); fclose(f); return 1; }
            if (only && !strstr(v.name, only)) continue;
            total++;
            if (!run_vec(&e, &v, 0)) {
                failed++;
                if (shown < max_fail) {
                    shown++;
                    print_case(&v);
                    run_vec(&e, &v, 1);
                }
            } else if (verbose) {
                printf("  ok   %s\n", v.name);
            }
        }
        fclose(f);
    }
    if (files == 0) {
        fprintf(stderr, "usage: b32_insntest [-v] [-soft] [-run | -jit] [-max-fail N] [-only SUBSTRING] FILE...\n");
        return 2;
    }
    printf("%ld cases, %ld passed, %ld failed\n", total, total - failed, failed);
    b32_cpu_destroy(e.cpu);
    b32_mem_destroy(e.mem);
    return failed ? 1 : 0;
}
