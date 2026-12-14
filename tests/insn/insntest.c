/*
 * b32_insntest: replays hardware instruction vectors through the emulator.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * Usage: b32_insntest [-v] [-max-fail N] [-only SUBSTRING] FILE...
 * Each line of a vector file (written by b32_refgen) holds one instruction,
 * the input state and the state the real CPU produced. This program sets the
 * same state up in guest memory, executes the instruction with
 * b32_cpu_step, and compares registers, eip, the defined status flags, DF,
 * the data window, the live part of the stack window and any fault.
 */
#include "bridge32/bridge32.h"
#include "spec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define LINE_MAX_LEN 4096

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
    char *f[12];
    int n, i;
    char *p;
    size_t L = strlen(line);
    while (L && (line[L - 1] == '\n' || line[L - 1] == '\r')) line[--L] = 0;
    if (L == 0 || line[0] == '#') return 0;
    n = split(line, f, 12);
    if (n != 11) return -1;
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
    return 1;
}

static const char *exit_fault(b32_exit e)
{
    switch (e) {
    case B32_EXIT_BUDGET: return "-";
    case B32_EXIT_DE: return "DE";
    case B32_EXIT_UD: return "UD";
    case B32_EXIT_GP: case B32_EXIT_PAGE_FAULT: return "GP";
    case B32_EXIT_INT: return "TRAP";
    default: return "OTHER";
    }
}

static const char *regname[8] = { "eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi" };

typedef struct { b32_mem *mem; b32_cpu *cpu; } emu;

/* Returns 1 on match. Prints the differences when `report` is set. */
static int run_vec(emu *e, const vec *v, int report)
{
    b32_cpu *c = e->cpu;
    b32_exit_info info;
    uint8_t code[48], data[SPEC_DATA_WIN], stack[SPEC_STACK_WIN];
    uint32_t got_regs[8], got_flags, got_eip, sp;
    const char *got_fault;
    int ok = 1, i;

    memset(code, 0xCC, sizeof code);
    memcpy(code, v->insn, (size_t)v->len);
    b32_mem_write(e->mem, SPEC_INSN_ADDR, code, sizeof code);
    b32_mem_write(e->mem, SPEC_DATA_LO, v->in_data, SPEC_DATA_WIN);
    b32_mem_write(e->mem, SPEC_STACK_LO, v->in_stack, SPEC_STACK_WIN);
    b32_cpu_reset(c);
    for (i = 0; i < 8; i++) b32_cpu_set_reg(c, (b32_reg)i, v->in_regs[i]);
    b32_cpu_set_eflags(c, v->in_flags);
    b32_cpu_set_eip(c, SPEC_INSN_ADDR);

    b32_cpu_step(c, &info);

    for (i = 0; i < 8; i++) got_regs[i] = b32_cpu_get_reg(c, (b32_reg)i);
    got_flags = b32_cpu_get_eflags(c);
    got_eip = b32_cpu_get_eip(c);
    got_fault = exit_fault(info.reason);
    b32_mem_read(e->mem, SPEC_DATA_LO, data, SPEC_DATA_WIN);
    b32_mem_read(e->mem, SPEC_STACK_LO, stack, SPEC_STACK_WIN);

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

    e.mem = b32_mem_create();
    if (!e.mem) { fprintf(stderr, "cannot reserve guest memory\n"); return 1; }
    if (b32_mem_map(e.mem, SPEC_REGION, SPEC_REGION_SIZE, B32_PROT_RW) != B32_OK ||
        b32_mem_map(e.mem, SPEC_CODE, SPEC_CODE_SIZE, B32_PROT_RWX) != B32_OK) {
        fprintf(stderr, "cannot map the test region\n");
        return 1;
    }
    e.cpu = b32_cpu_create(e.mem);

    for (i = 1; i < argc; i++) {
        FILE *f;
        long lineno = 0;
        if (!strcmp(argv[i], "-v")) { verbose = 1; continue; }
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
        fprintf(stderr, "usage: b32_insntest [-v] [-max-fail N] [-only SUBSTRING] FILE...\n");
        return 2;
    }
    printf("%ld cases, %ld passed, %ld failed\n", total, total - failed, failed);
    b32_cpu_destroy(e.cpu);
    b32_mem_destroy(e.mem);
    return failed ? 1 : 0;
}
