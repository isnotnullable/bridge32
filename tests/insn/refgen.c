/*
 * b32_refgen: runs generated single-instruction cases on the real CPU and
 * writes what it observed. Must be built as a 32-bit x86 program (Linux
 * i386 or Win32); it runs on any x86-64 machine.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * How one case runs: a small stub saves the host registers, loads the case's
 * registers, and pops eflags with TF set directly in front of the test
 * instruction. The single-step trap fires right after that one instruction
 * (or the instruction faults first). The trap handler records the complete
 * register state from the signal/exception context and resumes at a restore
 * routine that returns to C. Control flow, faults and stack effects are all
 * captured the same way.
 *
 * Usage: b32_refgen [-seed N] [-per N] [-only SUBSTRING] [-o FILE] [-v]
 * -v prints each case to stderr before it runs, to find one that crashes.
 */
#if !defined(_WIN32)
#  define _GNU_SOURCE 1
#endif

#include "spec.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if !defined(__i386__) && !defined(_M_IX86)
#  error "b32_refgen must be built as a 32-bit x86 program"
#endif

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <intrin.h>
#else
#  include <signal.h>
#  include <sys/mman.h>
#  include <ucontext.h>
#  include <cpuid.h>
#endif

/* Stub layout inside the code page. */
#define STUB_RESTORE (SPEC_CODE + 0x800u)

/* State shared with the stub (absolute addresses are baked into it). */
static volatile uint32_t g_host_esp;
static volatile uint32_t g_guest_esp_m4;
static volatile uint32_t g_in_regs[8];      /* popad order */

/* What the trap handler saw. */
static volatile uint32_t g_out_regs[8];     /* eax..edi */
static volatile uint32_t g_out_eip, g_out_eflags;
static volatile int g_fault;                /* 0 none, else a code below */
static volatile int g_rep;                  /* keep stepping while eip stays on the insn */
static volatile uint16_t g_host_cw;
static volatile uint32_t g_host_mxcsr;
static volatile int g_have_fx;

/* x87/SSE state: loaded with fxrstor right before the case, captured
 * from the trap context afterwards. */
#if defined(_MSC_VER)
static __declspec(align(16)) uint8_t g_fx_in[512];
#else
static uint8_t g_fx_in[512] __attribute__((aligned(16)));
#endif
static uint8_t g_fx_out[SPEC_FX_SIZE];
static uint32_t g_entry;

enum { F_NONE = 0, F_DE, F_UD, F_GP, F_TRAP, F_OTHER, F_MF };
/* MF: an x87 (#MF) or SSE (#XM) floating-point error */
static const char *fault_name[] = { "-", "DE", "UD", "GP", "TRAP", "OTHER", "MF" };

static uint8_t *code_page;
static uint8_t *region;

static void put32(uint8_t *p, uint32_t v) { memcpy(p, &v, 4); }

static void build_stub(void)
{
    /* Prologue ends exactly at SPEC_INSN_ADDR so popfd is immediately
     * followed by the test instruction. */
    uint8_t s[64];
    int n = 0;
    uint32_t start;
    uint8_t *r = code_page + (STUB_RESTORE - SPEC_CODE);
    s[n++] = 0x60;                                              /* pushad            */
    s[n++] = 0x9C;                                              /* pushfd            */
    s[n++] = 0xD9; s[n++] = 0x3D; put32(s + n, (uint32_t)(uintptr_t)&g_host_cw); n += 4;          /* fnstcw [host_cw]  */
    s[n++] = 0x0F; s[n++] = 0xAE; s[n++] = 0x1D; put32(s + n, (uint32_t)(uintptr_t)&g_host_mxcsr); n += 4; /* stmxcsr */
    s[n++] = 0x0F; s[n++] = 0xAE; s[n++] = 0x0D; put32(s + n, (uint32_t)(uintptr_t)g_fx_in); n += 4;     /* fxrstor */
    s[n++] = 0x89; s[n++] = 0x25; put32(s + n, (uint32_t)(uintptr_t)&g_host_esp); n += 4;   /* mov [host_esp], esp */
    s[n++] = 0xBC; put32(s + n, (uint32_t)(uintptr_t)g_in_regs); n += 4;                  /* mov esp, in_regs    */
    s[n++] = 0x61;                                              /* popad             */
    s[n++] = 0x8B; s[n++] = 0x25; put32(s + n, (uint32_t)(uintptr_t)&g_guest_esp_m4); n += 4; /* mov esp, [slot]  */
    s[n++] = 0x9D;                                              /* popfd (TF set)    */
    start = SPEC_INSN_ADDR - SPEC_CODE - (uint32_t)n;
    memcpy(code_page + start, s, (size_t)n);
    g_entry = SPEC_CODE + start;
    /* restore: fninit; fldcw [host_cw]; ldmxcsr [host_mxcsr]; popfd; popad; ret */
    n = 0;
    r[n++] = 0xDB; r[n++] = 0xE3;
    r[n++] = 0xD9; r[n++] = 0x2D; put32(r + n, (uint32_t)(uintptr_t)&g_host_cw); n += 4;
    r[n++] = 0x0F; r[n++] = 0xAE; r[n++] = 0x15; put32(r + n, (uint32_t)(uintptr_t)&g_host_mxcsr); n += 4;
    r[n++] = 0x9D;
    r[n++] = 0x61;
    r[n++] = 0xC3;
}

static void (*stub_entry(void))(void)
{
    return (void (*)(void))(uintptr_t)g_entry;
}

#ifdef _WIN32

static LONG CALLBACK veh(PEXCEPTION_POINTERS ep)
{
    PCONTEXT x = ep->ContextRecord;
    DWORD code = ep->ExceptionRecord->ExceptionCode;
    if (x->Eip < SPEC_CODE || x->Eip >= SPEC_CODE + SPEC_CODE_SIZE) {
        /* Only exceptions raised inside the code page are ours, except a
         * single-step trap after a branch out of it. */
        if (code != EXCEPTION_SINGLE_STEP) return EXCEPTION_CONTINUE_SEARCH;
    }
    if (code == EXCEPTION_SINGLE_STEP && g_rep && x->Eip == SPEC_INSN_ADDR) {
        x->EFlags |= 0x100u;          /* next rep iteration */
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    switch (code) {
    case EXCEPTION_SINGLE_STEP:            g_fault = F_NONE; break;
    case EXCEPTION_INT_DIVIDE_BY_ZERO:
    case EXCEPTION_INT_OVERFLOW:           g_fault = F_DE; break;
    case EXCEPTION_ILLEGAL_INSTRUCTION:    g_fault = F_UD; break;
    case EXCEPTION_ACCESS_VIOLATION:
    case EXCEPTION_PRIV_INSTRUCTION:       g_fault = F_GP; break;
    case EXCEPTION_BREAKPOINT:             g_fault = F_TRAP; break;
    case EXCEPTION_FLT_DENORMAL_OPERAND: case EXCEPTION_FLT_DIVIDE_BY_ZERO:
    case EXCEPTION_FLT_INEXACT_RESULT: case EXCEPTION_FLT_INVALID_OPERATION:
    case EXCEPTION_FLT_OVERFLOW: case EXCEPTION_FLT_STACK_CHECK:
    case EXCEPTION_FLT_UNDERFLOW: case 0xC00002B4: case 0xC00002B5:
                                           g_fault = F_MF; break;
    default:                               g_fault = F_OTHER; break;
    }
    g_out_regs[0] = x->Eax; g_out_regs[1] = x->Ecx; g_out_regs[2] = x->Edx; g_out_regs[3] = x->Ebx;
    g_out_regs[4] = x->Esp; g_out_regs[5] = x->Ebp; g_out_regs[6] = x->Esi; g_out_regs[7] = x->Edi;
    g_out_eip = x->Eip;
    g_out_eflags = x->EFlags;
    if ((x->ContextFlags & CONTEXT_EXTENDED_REGISTERS) == CONTEXT_EXTENDED_REGISTERS) {
        memcpy(g_fx_out, x->ExtendedRegisters, SPEC_FX_SIZE);
        g_have_fx = 1;
    }
    x->Eip = STUB_RESTORE;
    x->Esp = g_host_esp;
    x->EFlags &= ~0x100u;
    return EXCEPTION_CONTINUE_EXECUTION;
}

static LONG WINAPI unhandled(PEXCEPTION_POINTERS ep)
{
    fprintf(stderr, "b32_refgen: unhandled exception %08lx at eip %08lx esp %08lx\n",
            (unsigned long)ep->ExceptionRecord->ExceptionCode,
            (unsigned long)ep->ContextRecord->Eip, (unsigned long)ep->ContextRecord->Esp);
    fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

/* The exception dispatcher checks that esp lies inside the thread's stack
 * as the TEB records it. While a case runs, esp is in the scratch region,
 * so the TEB limits are widened to cover it for the duration. */
static void *saved_stack_base, *saved_stack_limit;
static void stack_limits_enter(void)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    saved_stack_base = tib->StackBase;
    saved_stack_limit = tib->StackLimit;
    tib->StackLimit = (void *)(uintptr_t)SPEC_REGION;
    tib->StackBase = (void *)(uintptr_t)(SPEC_REGION + SPEC_REGION_SIZE);
}
static void stack_limits_leave(void)
{
    NT_TIB *tib = (NT_TIB *)NtCurrentTeb();
    tib->StackBase = saved_stack_base;
    tib->StackLimit = saved_stack_limit;
}

static int platform_init(void)
{
    SetUnhandledExceptionFilter(unhandled);
    region = (uint8_t *)VirtualAlloc((void *)(uintptr_t)SPEC_REGION, SPEC_REGION_SIZE,
                                     MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    code_page = (uint8_t *)VirtualAlloc((void *)(uintptr_t)SPEC_CODE, SPEC_CODE_SIZE,
                                        MEM_RESERVE | MEM_COMMIT, PAGE_EXECUTE_READWRITE);
    if ((uintptr_t)region != SPEC_REGION || (uintptr_t)code_page != SPEC_CODE) {
        fprintf(stderr, "b32_refgen: VirtualAlloc at fixed addresses failed (error %lu)\n",
                (unsigned long)GetLastError());
        return 0;
    }
    AddVectoredExceptionHandler(1, veh);
    return 1;
}

static void cpu_brand(char *out, size_t n)
{
    int r[4], i;
    char b[49] = { 0 };
    __cpuid(r, (int)0x80000000);
    if ((unsigned)r[0] >= 0x80000004u) {
        for (i = 0; i < 3; i++) { __cpuid(r, (int)(0x80000002u + (unsigned)i)); memcpy(b + 16 * i, r, 16); }
    }
    snprintf(out, n, "%s", b);
}

#else /* Linux i386 */

static void stack_limits_enter(void) { }
static void stack_limits_leave(void) { }

static void on_signal(int sig, siginfo_t *si, void *ctx)
{
    ucontext_t *uc = (ucontext_t *)ctx;
    greg_t *gr = uc->uc_mcontext.gregs;
    (void)si;
    if (sig == SIGTRAP && gr[REG_TRAPNO] == 1 && g_rep && (uint32_t)gr[REG_EIP] == SPEC_INSN_ADDR)
        return;                       /* next rep iteration; TF is still set */
    switch (sig) {
    case SIGTRAP: g_fault = (gr[REG_TRAPNO] == 1) ? F_NONE : F_TRAP; break;
    case SIGFPE:  g_fault = gr[REG_TRAPNO] == 0 ? F_DE : F_MF; break;
    case SIGILL:  g_fault = F_UD; break;
    case SIGSEGV: case SIGBUS: g_fault = F_GP; break;
    default:      g_fault = F_OTHER; break;
    }
    g_out_regs[0] = (uint32_t)gr[REG_EAX]; g_out_regs[1] = (uint32_t)gr[REG_ECX];
    g_out_regs[2] = (uint32_t)gr[REG_EDX]; g_out_regs[3] = (uint32_t)gr[REG_EBX];
    g_out_regs[4] = (uint32_t)gr[REG_UESP]; g_out_regs[5] = (uint32_t)gr[REG_EBP];
    g_out_regs[6] = (uint32_t)gr[REG_ESI]; g_out_regs[7] = (uint32_t)gr[REG_EDI];
    g_out_eip = (uint32_t)gr[REG_EIP];
    g_out_eflags = (uint32_t)gr[REG_EFL];
    if (uc->uc_mcontext.fpregs) {
        /* the kernel's 32-bit frame: the legacy FSAVE image, then status
         * and magic (0 when FXSAVE data follows), then the FXSAVE image */
        const uint8_t *fp = (const uint8_t *)uc->uc_mcontext.fpregs;
        if (fp[110] == 0 && fp[111] == 0) {
            memcpy(g_fx_out, fp + 112, SPEC_FX_SIZE);
            g_have_fx = 1;
        }
    }
    gr[REG_EIP] = (greg_t)STUB_RESTORE;
    gr[REG_UESP] = (greg_t)g_host_esp;
    gr[REG_ESP] = (greg_t)g_host_esp;
    gr[REG_EFL] &= ~(greg_t)0x100;
}

static int platform_init(void)
{
    static uint8_t altstack[256 * 1024];
    stack_t ss;
    struct sigaction sa;
    int sigs[] = { SIGTRAP, SIGFPE, SIGILL, SIGSEGV, SIGBUS };
    unsigned i;

    region = (uint8_t *)mmap((void *)(uintptr_t)SPEC_REGION, SPEC_REGION_SIZE, PROT_READ | PROT_WRITE,
                             MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    code_page = (uint8_t *)mmap((void *)(uintptr_t)SPEC_CODE, SPEC_CODE_SIZE, PROT_READ | PROT_WRITE | PROT_EXEC,
                                MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
    if ((uintptr_t)region != SPEC_REGION || (uintptr_t)code_page != SPEC_CODE) return 0;

    ss.ss_sp = altstack;
    ss.ss_size = sizeof altstack;
    ss.ss_flags = 0;
    if (sigaltstack(&ss, NULL) != 0) return 0;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = on_signal;
    sa.sa_flags = SA_SIGINFO | SA_ONSTACK | SA_NODEFER;
    sigemptyset(&sa.sa_mask);
    for (i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        if (sigaction(sigs[i], &sa, NULL) != 0) return 0;
    return 1;
}

static void cpu_brand(char *out, size_t n)
{
    unsigned r[4], i;
    char b[49] = { 0 };
    if (__get_cpuid(0x80000000u, &r[0], &r[1], &r[2], &r[3]) && r[0] >= 0x80000004u) {
        for (i = 0; i < 3; i++) {
            __get_cpuid(0x80000002u + i, &r[0], &r[1], &r[2], &r[3]);
            memcpy(b + 16 * i, r, 16);
        }
    }
    snprintf(out, n, "%s", b);
}

#endif

static void hex(FILE *f, const uint8_t *p, size_t n)
{
    size_t i;
    for (i = 0; i < n; i++) fprintf(f, "%02x", p[i]);
}

static void run_case(const spec_case *cin, FILE *out)
{
    spec_case cc = *cin, *c = &cc;
    uint8_t *stack = region + (SPEC_STACK_LO - SPEC_REGION);
    uint8_t *data = region + (SPEC_DATA_LO - SPEC_REGION);
    uint8_t out_data[SPEC_DATA_WIN], out_stack[SPEC_STACK_WIN];
    uint32_t flags_tf = c->eflags | 0x100u;
    int i;

    /* The popfd slot just below esp is part of the recorded input, so the
     * emulator sees the same bytes there. */
    memcpy(&c->stack[c->regs[4] - 4 - SPEC_STACK_LO], &flags_tf, 4);
    memcpy(stack, c->stack, SPEC_STACK_WIN);
    memcpy(data, c->data, SPEC_DATA_WIN);
    g_rep = (c->fix & SPEC_FIX_REP) != 0;
    g_guest_esp_m4 = c->regs[4] - 4;

    g_in_regs[0] = c->regs[7]; g_in_regs[1] = c->regs[6]; g_in_regs[2] = c->regs[5];
    g_in_regs[3] = 0;          g_in_regs[4] = c->regs[3]; g_in_regs[5] = c->regs[2];
    g_in_regs[6] = c->regs[1]; g_in_regs[7] = c->regs[0];

    memset(code_page + (SPEC_INSN_ADDR - SPEC_CODE), 0xCC, 32);
    memcpy(code_page + (SPEC_INSN_ADDR - SPEC_CODE), c->insn, (size_t)c->len);
    g_fault = F_OTHER;
    memset(g_fx_in, 0, sizeof g_fx_in);
    memcpy(g_fx_in, c->fx, SPEC_FX_SIZE);
    memset(g_fx_out, 0, sizeof g_fx_out);
    g_have_fx = 0;

    stack_limits_enter();
    stub_entry()();
    stack_limits_leave();

    memcpy(out_data, data, SPEC_DATA_WIN);
    memcpy(out_stack, stack, SPEC_STACK_WIN);
    if (c->fix & SPEC_FIX_PUSHF) {
        uint32_t sp = g_out_regs[4];
        if (sp >= SPEC_STACK_LO && sp + 2 <= SPEC_STACK_LO + SPEC_STACK_WIN)
            out_stack[sp - SPEC_STACK_LO + 1] &= 0xFEu;             /* TF is bit 8 */
    }

    /* name|insn|in regs + eflags|in data|in stack|out regs + eflags + eip|out data|out stack|flagmask|regmask|fault */
    fprintf(out, "%s|", c->name);
    hex(out, c->insn, (size_t)c->len);
    fputc('|', out);
    for (i = 0; i < 8; i++) fprintf(out, "%08x ", (unsigned)c->regs[i]);
    fprintf(out, "%08x|", (unsigned)c->eflags);
    hex(out, c->data, SPEC_DATA_WIN);
    fputc('|', out);
    hex(out, c->stack, SPEC_STACK_WIN);
    fputc('|', out);
    for (i = 0; i < 8; i++) fprintf(out, "%08x ", (unsigned)g_out_regs[i]);
    fprintf(out, "%08x %08x|", (unsigned)(g_out_eflags & ~0x10100u), (unsigned)g_out_eip);
    if (memcmp(out_data, c->data, SPEC_DATA_WIN) == 0) fputc('=', out); else hex(out, out_data, SPEC_DATA_WIN);
    fputc('|', out);
    if (memcmp(out_stack, c->stack, SPEC_STACK_WIN) == 0) fputc('=', out); else hex(out, out_stack, SPEC_STACK_WIN);
    fprintf(out, "|%03x|%02x|%s", (unsigned)c->flagmask, (unsigned)c->regmask, fault_name[g_fault]);
    if (c->fp) {
        /* |fx in|fx out|fsw mask|compare mode */
        fputc('|', out);
        hex(out, c->fx, SPEC_FX_SIZE);
        fputc('|', out);
        if (g_have_fx) hex(out, g_fx_out, SPEC_FX_SIZE); else fputc('?', out);
        fprintf(out, "|%04x|%d", (unsigned)c->fswmask, c->fpcmp);
    }
    fputc('\n', out);
}

int main(int argc, char **argv)
{
    uint64_t seed = 1;
    int per = 32, t, i, n, verbose = 0;
    const char *only = NULL, *path = NULL;
    FILE *out = stdout;
    char brand[64];

    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-seed") && i + 1 < argc) seed = strtoull(argv[++i], NULL, 0);
        else if (!strcmp(argv[i], "-per") && i + 1 < argc) per = atoi(argv[++i]);
        else if (!strcmp(argv[i], "-only") && i + 1 < argc) only = argv[++i];
        else if (!strcmp(argv[i], "-o") && i + 1 < argc) path = argv[++i];
        else if (!strcmp(argv[i], "-v")) verbose = 1;
        else { fprintf(stderr, "usage: b32_refgen [-seed N] [-per N] [-only SUBSTRING] [-o FILE] [-v]\n"); return 2; }
    }
    if (seed == 0) seed = 1;
    if (!platform_init()) { fprintf(stderr, "b32_refgen: cannot map the fixed test addresses\n"); return 1; }
    build_stub();
    if (path && !(out = fopen(path, "w"))) { perror(path); return 1; }

    cpu_brand(brand, sizeof brand);
    fprintf(out, "# bridge32 instruction vectors v2\n# cpu: %s\n# seed: %llu per: %d\n",
            brand, (unsigned long long)seed, per);
    n = spec_template_count();
    for (t = 0; t < n; t++) {
        uint64_t rng = seed * 0x9E3779B97F4A7C15ull + (uint64_t)t * 0x632BE59BD9B4E019ull;
        if (only && !strstr(spec_template_name(t), only)) continue;
        if (rng == 0) rng = 1;
        for (i = 0; i < per; i++) {
            spec_case c;
            spec_make(t, &rng, &c);
            if (verbose) {
                int k;
                fprintf(stderr, "%s #%d:", c.name, i);
                for (k = 0; k < c.len; k++) fprintf(stderr, " %02x", c.insn[k]);
                fprintf(stderr, "\n");
                fflush(stderr);
            }
            run_case(&c, out);
        }
    }
    if (out != stdout) fclose(out);
    return 0;
}
