/*
 * bridge32: load and run 32-bit x86 code inside a 64-bit host.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * This is the public C API. Everything here is plain C11 and can be called
 * from C or C++. Guest addresses are 32-bit offsets into a 4 GiB region the
 * library reserves; host code never hands raw host pointers to the guest.
 */
#ifndef BRIDGE32_H
#define BRIDGE32_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(BRIDGE32_SHARED)
#  ifdef BRIDGE32_BUILDING
#    define B32_API __declspec(dllexport)
#  else
#    define B32_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(BRIDGE32_SHARED)
#  define B32_API __attribute__((visibility("default")))
#else
#  define B32_API
#endif

#define BRIDGE32_VERSION_MAJOR 0
#define BRIDGE32_VERSION_MINOR 1
#define BRIDGE32_VERSION_PATCH 0

/* Names from before 1.0 (b32_hle_fn, B32_CDECL, b32_format, ...) stay
 * available as aliases of the new ones through 1.x. Define
 * BRIDGE32_NO_DEPRECATED before including this header to leave them out. */

/* Returns "MAJOR.MINOR.PATCH". */
B32_API const char *b32_version(void);

/* ------------------------------------------------------------------------ */
/* Guest memory                                                             */
/* ------------------------------------------------------------------------ */

typedef struct b32_mem b32_mem;

/* Page protection bits for b32_mem_map / b32_mem_protect. */
enum {
    B32_PROT_NONE  = 0,
    B32_PROT_READ  = 1,
    B32_PROT_WRITE = 2,
    B32_PROT_EXEC  = 4,
    B32_PROT_RW    = B32_PROT_READ | B32_PROT_WRITE,
    B32_PROT_RX    = B32_PROT_READ | B32_PROT_EXEC,
    B32_PROT_RWX   = B32_PROT_READ | B32_PROT_WRITE | B32_PROT_EXEC
};

#define B32_PAGE_SIZE 4096u

/* Status codes. Zero is success; every failure is negative. */
typedef enum b32_status {
    B32_OK             = 0,
    B32_ERR_NOMEM      = -1, /* host allocation or reservation failed      */
    B32_ERR_INVAL      = -2, /* bad argument (unaligned, zero size, ...)   */
    B32_ERR_FAULT      = -3, /* guest address not mapped or not permitted  */
    B32_ERR_EXISTS     = -4, /* range already mapped                       */
    B32_ERR_UNSUPPORTED = -5, /* needs a layer not set up (b32_win32_*)   */
    B32_ERR_BADIMAGE   = -6, /* not a valid PE32 x86 image, or a corrupt one */
    B32_ERR_NOTFOUND   = -7, /* no such module, export or import            */
    B32_ERR_INIT       = -8  /* DllMain or a TLS callback failed or faulted  */
} b32_status;

/* Reserves the 4 GiB guest address space. Nothing is committed yet. */
B32_API b32_mem *b32_mem_create(void);
B32_API void     b32_mem_destroy(b32_mem *mem);

/* Commits [addr, addr+size) with the given protection. addr and size must be
 * page-aligned. Page 0 can never be mapped. New pages are zero-filled. */
B32_API b32_status b32_mem_map(b32_mem *mem, uint32_t addr, uint32_t size, int prot);
B32_API b32_status b32_mem_unmap(b32_mem *mem, uint32_t addr, uint32_t size);
B32_API b32_status b32_mem_protect(b32_mem *mem, uint32_t addr, uint32_t size, int prot);

/* Returns the protection of the page holding addr, or -1 when unmapped. */
B32_API int b32_mem_query(const b32_mem *mem, uint32_t addr);

/* Finds a free, page-aligned range of the given size at or above `hint`.
 * Returns 0 when nothing fits. Does not map it. */
B32_API uint32_t b32_mem_find_free(const b32_mem *mem, uint32_t hint, uint32_t size);

/* Host-side copies that ignore guest protection but require the pages to be
 * mapped. They invalidate any translated code they overwrite. */
B32_API b32_status b32_mem_read(const b32_mem *mem, uint32_t addr, void *dst, size_t size);
B32_API b32_status b32_mem_write(b32_mem *mem, uint32_t addr, const void *src, size_t size);

/* Host pointer for a guest range when the whole range is mapped, else NULL.
 * The pointer stays valid until the range is unmapped. Writing through it
 * does not invalidate translated code: call b32_mem_write for code. */
B32_API void *b32_mem_host_ptr(const b32_mem *mem, uint32_t addr, size_t size);

/* ------------------------------------------------------------------------ */
/* CPU                                                                      */
/* ------------------------------------------------------------------------ */

typedef struct b32_cpu b32_cpu;

/* General-purpose register indices, in x86 encoding order. */
typedef enum b32_reg {
    B32_EAX = 0, B32_ECX, B32_EDX, B32_EBX, B32_ESP, B32_EBP, B32_ESI, B32_EDI
} b32_reg;

/* Segment register indices, in x86 encoding order. */
typedef enum b32_seg {
    B32_ES = 0, B32_CS, B32_SS, B32_DS, B32_FS, B32_GS
} b32_seg;

/* EFLAGS bits the emulator keeps. */
enum {
    B32_FLAG_CF = 1u << 0,
    B32_FLAG_PF = 1u << 2,
    B32_FLAG_AF = 1u << 4,
    B32_FLAG_ZF = 1u << 6,
    B32_FLAG_SF = 1u << 7,
    B32_FLAG_TF = 1u << 8,
    B32_FLAG_IF = 1u << 9,
    B32_FLAG_DF = 1u << 10,
    B32_FLAG_OF = 1u << 11,
    B32_FLAG_NT = 1u << 14,
    B32_FLAG_AC = 1u << 18,
    B32_FLAG_ID = 1u << 21,
    B32_FLAGS_STATUS = B32_FLAG_CF | B32_FLAG_PF | B32_FLAG_AF |
                       B32_FLAG_ZF | B32_FLAG_SF | B32_FLAG_OF
};

/* Why b32_cpu_run returned. */
typedef enum b32_exit {
    B32_EXIT_NONE = 0,
    B32_EXIT_BUDGET,      /* the instruction budget ran out                    */
    B32_EXIT_STOP,        /* b32_cpu_stop was called                           */
    B32_EXIT_HLT,         /* hlt (privileged; reported, not executed)          */
    B32_EXIT_INT,         /* int n / int3 / into: see exit_info.vector         */
    B32_EXIT_UD,          /* invalid or unsupported opcode                     */
    B32_EXIT_DE,          /* divide error                                      */
    B32_EXIT_PAGE_FAULT,  /* see exit_info.fault_addr and exit_info.write      */
    B32_EXIT_GP,          /* general protection (privileged instruction, ...)  */
    B32_EXIT_SENTINEL,    /* eip reached the sentinel address                  */
    B32_EXIT_UNIMPLEMENTED, /* the guest called an import nobody implements     */
    B32_EXIT_HOST,        /* an HLE callback asked to stop with this reason    */
    B32_EXIT_FPU,         /* x87 error (#MF): an unmasked exception is pending */
    B32_EXIT_SIMD         /* SSE error (#XM): an unmasked MXCSR exception      */
} b32_exit;

typedef struct b32_exit_info {
    b32_exit reason;
    uint32_t eip;          /* eip of the instruction that caused the exit; for
                              INT, the eip after the int instruction            */
    uint32_t fault_addr;   /* PAGE_FAULT: the guest address                    */
    int      write;        /* PAGE_FAULT: 1 when the access was a write        */
    int      exec;         /* PAGE_FAULT: 1 when fetching instructions         */
    uint8_t  vector;       /* INT: the interrupt number                        */
    uint64_t executed;     /* instructions retired during this run call        */
    int      hle_index;    /* UNIMPLEMENTED / HOST: the HLE function, else -1  */
    uint32_t reserved[8];  /* zero; room for later fields                      */
} b32_exit_info;

B32_API b32_cpu *b32_cpu_create(b32_mem *mem);
B32_API void     b32_cpu_destroy(b32_cpu *cpu);
B32_API b32_mem *b32_cpu_mem(b32_cpu *cpu);

/* Resets registers: all zero, eflags 0x202, flat segments with base 0. */
B32_API void b32_cpu_reset(b32_cpu *cpu);

B32_API uint32_t b32_cpu_get_reg(const b32_cpu *cpu, b32_reg r);
B32_API void     b32_cpu_set_reg(b32_cpu *cpu, b32_reg r, uint32_t v);
B32_API uint32_t b32_cpu_get_eip(const b32_cpu *cpu);
B32_API void     b32_cpu_set_eip(b32_cpu *cpu, uint32_t eip);
B32_API uint32_t b32_cpu_get_eflags(const b32_cpu *cpu);
B32_API void     b32_cpu_set_eflags(b32_cpu *cpu, uint32_t eflags);

/* Segment bases. Only FS and GS bases are meaningful for user code (FS points
 * at the guest TEB on Windows); the others stay 0. */
B32_API void     b32_cpu_set_seg_base(b32_cpu *cpu, b32_seg s, uint32_t base);
B32_API uint32_t b32_cpu_get_seg_base(const b32_cpu *cpu, b32_seg s);
B32_API void     b32_cpu_set_seg_sel(b32_cpu *cpu, b32_seg s, uint16_t sel);
B32_API uint16_t b32_cpu_get_seg_sel(const b32_cpu *cpu, b32_seg s);

/* When eip reaches `addr` before executing it, run returns B32_EXIT_SENTINEL.
 * 0 disables it. Used by host-to-guest calls for the return address. */
B32_API void b32_cpu_set_sentinel(b32_cpu *cpu, uint32_t addr);

/* x87 and SSE state in the 512-byte FXSAVE layout (Intel SDM vol. 2,
 * FXSAVE): control and status words, the abridged tag byte, ST0-ST7 and
 * XMM0-XMM7, MXCSR. Setting fails with B32_ERR_INVAL on reserved MXCSR
 * bits. */
B32_API void       b32_cpu_get_fxstate(const b32_cpu *cpu, uint8_t out[512]);
B32_API b32_status b32_cpu_set_fxstate(b32_cpu *cpu, const uint8_t in[512]);

/* Whose results to give where Intel and AMD CPUs differ. Today that is the
 * rcpps/rcpss/rsqrtps/rsqrtss approximations. HOST (the default) uses the
 * host's own instruction on x86 hosts, so a guest gets what native code on
 * the same machine gets, and Intel's results on other hosts. INTEL and AMD
 * give that vendor's results on any host, from tables recorded on real
 * CPUs; use them when results must not depend on the machine (replays,
 * comparisons). */
typedef enum b32_fp_model {
    B32_FPMODEL_HOST = 0,
    B32_FPMODEL_INTEL,
    B32_FPMODEL_AMD
} b32_fp_model;

B32_API void         b32_cpu_set_fp_model(b32_cpu *cpu, b32_fp_model model);
B32_API b32_fp_model b32_cpu_get_fp_model(const b32_cpu *cpu);

/* On x86-64 hosts, SSE arithmetic and x87 + - * / run on the host's own
 * units while the guest masks every floating-point exception, which gives
 * the same results and flags much faster. soft = 1 forces the portable
 * software float core everywhere (for testing it, or for results that must
 * not depend on the host). Returns 1 when the host paths exist. */
B32_API int b32_cpu_set_soft_fp(b32_cpu *cpu, int soft);

/* On x86-64 hosts (Windows, Linux, macOS) guest code is translated to host
 * code by a JIT; elsewhere it is interpreted. enable = 0 makes this CPU use
 * the interpreter only (for testing, or to compare). Returns 1 when the JIT
 * is in use after the call. The JIT is on by default where it exists,
 * unless the environment variable BRIDGE32_JIT is set to 0. */
B32_API int b32_cpu_set_jit(b32_cpu *cpu, int enable);

/* Runs until an exit. `budget` caps the instructions executed (0 means no
 * cap). Translated code checks the cap now and then (at backward and
 * indirect jumps, not at each one), so a run usually retires somewhat more
 * instructions than asked: use it as a time slice, not as an exact count.
 * The interpreter stops at the first block boundary past the cap, and
 * b32_cpu_step is exact. Faults leave eip at the faulting
 * instruction with no architectural state changed by it. */
B32_API b32_exit b32_cpu_run(b32_cpu *cpu, uint64_t budget, b32_exit_info *info);

/* Executes exactly one instruction (used by tests and debuggers). */
B32_API b32_exit b32_cpu_step(b32_cpu *cpu, b32_exit_info *info);

/* Asks a running b32_cpu_run to return B32_EXIT_STOP at the next block
 * boundary. Safe to call from a host callback running inside the guest. */
B32_API void b32_cpu_stop(b32_cpu *cpu);

/* Drops all translated code. */
B32_API void b32_cpu_flush_code(b32_cpu *cpu);

/* Statistics, for profiling. */
typedef struct b32_cpu_stats {
    uint64_t instructions;  /* retired since creation                */
    uint64_t blocks_built;  /* blocks decoded                        */
    uint64_t block_hits;    /* block lookups that found a block      */
    uint64_t flushes;       /* translation cache flushes             */
    uint64_t blocks_jitted; /* blocks translated to host code        */
    uint64_t reserved[4];   /* zero; room for later counters         */
} b32_cpu_stats;

B32_API void b32_cpu_get_stats(const b32_cpu *cpu, b32_cpu_stats *out);

/* ------------------------------------------------------------------------ */
/* HLE: host functions the guest can call                                   */
/* ------------------------------------------------------------------------ */

/* Host functions come in two kinds. A raw function (b32_raw_fn) reads its
 * own arguments off the guest stack and sets registers itself; a typed one
 * (b32_host_fn, below) gets its arguments and result through a signature.
 * Typed functions are what most embedders and modules want; the raw kind
 * and the HLE table here are the layer underneath.
 *
 * A raw host function called from guest code. On entry esp points at the
 * guest return address, so argument i is at esp + 4 + 4*i (see
 * b32_hle_arg). Set the result in eax (and edx, or st(0)). The thunk
 * performs the return itself, popping the bytes it was built with. */
typedef void (*b32_raw_fn)(b32_cpu *cpu, void *user);

/* Registers a host function and returns its index, or -1 on failure. */
B32_API int b32_cpu_add_hle(b32_cpu *cpu, b32_raw_fn fn, void *user);

/* Guest bytes of a thunk that calls HLE function `index` and then returns,
 * popping `pop_bytes` of arguments (stdcall) or none (cdecl). The thunk
 * starts with 0F 3F, an opcode no x86 CPU defines, followed by the index.
 * Returns the number of bytes written to out (at most B32_HLE_THUNK_SIZE). */
#define B32_HLE_THUNK_SIZE 9
B32_API unsigned b32_hle_thunk(uint8_t *out, int index, uint16_t pop_bytes);

/* Inside an HLE callback: argument i of the guest call (0 if unreadable). */
B32_API uint32_t b32_hle_arg(b32_cpu *cpu, unsigned i);

/* Inside an HLE callback: end the current b32_cpu_run once this call
 * returns, with the given reason (normally B32_EXIT_HOST). */
B32_API void b32_cpu_request_exit(b32_cpu *cpu, b32_exit reason);

/* ------------------------------------------------------------------------ */
/* Process: guest memory, a CPU, loaded modules and imports                 */
/* ------------------------------------------------------------------------ */

typedef struct b32_process b32_process;
typedef struct b32_module b32_module;

typedef enum b32_log_level {
    B32_LOG_DEBUG = 0, B32_LOG_INFO, B32_LOG_WARN, B32_LOG_ERROR
} b32_log_level;

typedef struct b32_process_config {
    uint32_t stack_size;    /* guest stack size; 0 means 1 MiB */
    /* Receives loader and import messages. NULL discards them, errors
     * included; b32_process_error_text still has the latest failure. */
    void (*log)(void *user, b32_log_level level, const char *msg);
    /* Called for a DLL the guest imports that is neither loaded nor
     * provided through b32_process_add_import. Return 1 and set *data and
     * *size to load it from those bytes, or 0 to leave it unresolved. The
     * bytes are passed back to release_dll (if set) once loaded. */
    int  (*find_dll)(void *user, const char *name, const void **data, size_t *size);
    void (*release_dll)(void *user, const void *data);
    void *user;
    uint32_t reserved[8];   /* zero; room for later settings */
} b32_process_config;

/* Creates a process: reserves guest memory, creates the CPU, and sets up a
 * guest stack, TEB and PEB (fs points at the TEB). cfg may be NULL. */
B32_API b32_process *b32_process_create(const b32_process_config *cfg);
B32_API void         b32_process_destroy(b32_process *p);
B32_API b32_cpu     *b32_process_cpu(b32_process *p);
B32_API b32_mem     *b32_process_mem(b32_process *p);

/* Text describing the most recent failure (a bad image, an unresolved
 * import the guest called, ...). Never NULL. Not the guest's GetLastError
 * value: that is b32_process_get_last_error. */
B32_API const char *b32_process_error_text(const b32_process *p);

/* Sets that text (printf-style) and sends it to the log as an error. For a
 * host function that ends the run (b32_process_request_exit), so the
 * caller of b32_process_call can see why. */
B32_API void b32_process_set_error_text(b32_process *p, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 2, 3)))
#endif
    ;

/* Writes a message to the process log (b32_process_config.log), printf-
 * style. Does nothing when the process has no log. */
B32_API void b32_process_log(b32_process *p, b32_log_level level, const char *fmt, ...)
#if defined(__GNUC__)
    __attribute__((format(printf, 3, 4)))
#endif
    ;

/* Called once by b32_process_destroy, after every guest thread has ended
 * and the Windows layer's handles are closed, while guest memory is still
 * there: for a module to free what it keeps for the process. Hooks run in
 * reverse order of registration. */
typedef void (*b32_destroy_fn)(b32_process *p, void *user);
B32_API b32_status b32_process_on_destroy(b32_process *p, b32_destroy_fn fn, void *user);

/* Provides a host function for an import. dll is matched without regard
 * to case or a ".dll" suffix. pop_bytes is the stdcall argument size (0
 * for cdecl). A later registration of the same import replaces an earlier
 * one, so a host can override a built-in. An import nobody provides
 * becomes a stub that logs its name and ends the run with
 * B32_EXIT_UNIMPLEMENTED when the guest calls it. */
B32_API b32_status b32_process_add_import(b32_process *p, const char *dll, const char *name,
                                          b32_raw_fn fn, void *user, uint16_t pop_bytes);
B32_API b32_status b32_process_add_import_ordinal(b32_process *p, const char *dll, uint16_t ordinal,
                                                  b32_raw_fn fn, void *user, uint16_t pop_bytes);

/* Loads a PE32 x86 DLL from memory: maps its sections (at its preferred
 * base when free, otherwise relocated), resolves imports (including
 * delay-load imports) against loaded modules, host imports and find_dll,
 * sets section protections, then runs TLS callbacks and DllMain with
 * DLL_PROCESS_ATTACH unless flags has B32_LOAD_NO_INIT. name is the module
 * name other images import it by; NULL uses the name in its export table. */
enum { B32_LOAD_NO_INIT = 1 };
B32_API b32_status b32_process_load(b32_process *p, const char *name, const void *data, size_t size,
                                    unsigned flags, b32_module **out);
/* Runs TLS callbacks and DllMain for a module loaded with B32_LOAD_NO_INIT. */
B32_API b32_status b32_module_init(b32_module *m);

B32_API b32_module *b32_process_find_module(b32_process *p, const char *name);
B32_API const char *b32_module_name(const b32_module *m);
B32_API uint32_t    b32_module_base(const b32_module *m);
B32_API uint32_t    b32_module_size(const b32_module *m);
B32_API uint32_t    b32_module_entry(const b32_module *m);   /* 0 if none */

/* Guest address of an export, following forwarders, or 0. */
B32_API uint32_t b32_module_export(b32_module *m, const char *name);
B32_API uint32_t b32_module_export_ordinal(b32_module *m, uint16_t ordinal);

/* Calls guest code from the host with 32-bit integer arguments. Arguments
 * are pushed right to left and the return address is the process sentinel.
 * All registers, eip and esp are restored afterwards, so it is safe to call
 * from inside an HLE callback. Returns B32_EXIT_NONE when the function
 * returned normally (eax in *ret), otherwise the exit that stopped it. */
typedef enum b32_callconv {
    B32_CC_CDECL = 0,    /* caller removes the arguments                    */
    B32_CC_STDCALL = 1,  /* callee removes them                             */
    B32_CC_THISCALL = 2, /* first argument in ecx, callee removes the rest  */
    B32_CC_FASTCALL = 3  /* first two small integer arguments in ecx, edx   */
} b32_callconv;
B32_API b32_exit b32_process_call(b32_process *p, uint32_t fn, b32_callconv cc,
                                  const uint32_t *args, unsigned nargs,
                                  uint32_t *ret, b32_exit_info *info);

/* ------------------------------------------------------------------------ */
/* Threads                                                                  */
/* ------------------------------------------------------------------------ */

/* A process starts single-threaded and stays so, at no cost, until a
 * second thread appears: the guest calls CreateThread or _beginthread(ex)
 * (with b32_process_add_win32), or a host thread attaches. From then on
 * the process is multithreaded for good. Each thread has its own CPU
 * state, guest stack, TEB and TLS, and the threads take turns: one at a
 * time runs guest code or is inside a b32_process_* call, and the others
 * wait for it to block (Sleep, WaitForSingleObject, a critical section
 * that is taken), to use up its time slice, or to return to the host. So
 * guest threads do not run in parallel, an instruction is never
 * interrupted half way, and host functions the guest calls never run two
 * at a time.
 *
 * Threads the guest made keep running after the host's call returns,
 * whenever no other thread holds the process. They call host functions
 * (imports, callbacks, the log, find_dll, the Windows layer's output and
 * clocks) from their own host threads: never two at a time, but not on
 * the thread that made the process. b32_process_destroy ends them.
 *
 * A host that calls into one process from several of its own threads
 * attaches each of them first, except the one thread that uses the process
 * unattached (it runs the guest's first thread). An attached thread's
 * calls run on its own guest thread; DLLs get DLL_THREAD_ATTACH and
 * DLL_THREAD_DETACH for it. Attach to a process that is still
 * single-threaded only while no other thread is inside a call into it.
 * Detach before the host thread ends and before b32_process_destroy.
 *
 * In a multithreaded process, b32_process_call, b32_process_call_sig,
 * b32_process_load, b32_module_init and the b32_process_malloc family take
 * the calling thread's turn themselves. Anything else that touches the
 * process (b32_mem_*, b32_cpu_* on b32_process_cpu, registering imports)
 * is safe from a host function the guest called, and otherwise only while
 * no guest thread can run. b32_process_cpu returns the CPU of the thread
 * whose turn it is: inside a host function, the calling guest thread's. */
B32_API b32_status b32_process_thread_attach(b32_process *p);
B32_API void       b32_process_thread_detach(b32_process *p);

/* 1 once the process has had a second thread. */
B32_API int b32_process_is_threaded(const b32_process *p);

/* For a host function the guest called that waits for something (a lock of
 * the host's, I/O, another thread): between begin and end the other guest
 * threads may run. Do not touch the process in between. They nest, and do
 * nothing in a single-threaded process. */
B32_API void b32_process_blocking_begin(b32_process *p);
B32_API void b32_process_blocking_end(b32_process *p);

/* ------------------------------------------------------------------------ */
/* Typed calls: signatures, callbacks both ways, varargs                    */
/* ------------------------------------------------------------------------ */

/* A signature names a function's result and argument types, one letter
 * each, as "RESULT(ARGS)":
 *
 *   v  void (result only; "i()" and "i(v)" both take no arguments)
 *   i  int32         u  uint32        p  guest pointer (a 32-bit address)
 *   c  int8          C  uint8         s  int16          S  uint16
 *   l  int64         f  float         d  double
 *   {N} a struct of N bytes, passed by value
 *   .  last in ARGS: variadic (cdecl only)
 *
 * so int printf(const char *, ...) is "i(p.)" and
 * float dot(vec3_t a, vec3_t b) taking two pointers is "f(pp)".
 * Calls follow 32-bit MSVC rules (MinGW matches them): float and double
 * results come back in st(0); structs of 1, 2, 4 or 8 bytes in eax or
 * edx:eax; larger structs through a hidden pointer passed first. At most
 * B32_SIG_MAX_ARGS arguments. */
#define B32_SIG_MAX_ARGS 32

/* One argument or result. Integers narrower than 32 bits use i or u. */
typedef union b32_val {
    int32_t  i;
    uint32_t u;
    int64_t  l;
    uint64_t ul;
    float    f;
    double   d;
    uint32_t p;   /* guest address */
    void    *h;   /* struct by value: host bytes (host-to-guest arguments)
                     or a host buffer of the struct's size (results) */
} b32_val;

/* A host function the guest calls through a signature. args holds one
 * value per argument. A struct argument arrives as the guest address of
 * its copy (args[i].p). For a variadic signature, args[nargs].p is the
 * guest address of the first variadic argument, which is what
 * b32_process_format takes. Set *ret for the result; for a struct result ret->h
 * already points at a zeroed host buffer of the struct's size to fill. */
typedef void (*b32_host_fn)(b32_process *p, void *user, const b32_val *args, b32_val *ret);

/* Provides an import as a typed host function. Like
 * b32_process_add_import, and the stdcall argument size comes from the
 * signature. B32_ERR_INVAL for a bad signature. */
B32_API b32_status b32_process_add_import_sig(b32_process *p, const char *dll, const char *name,
                                              b32_callconv cc, const char *signature,
                                              b32_host_fn fn, void *user);
B32_API b32_status b32_process_add_import_ordinal_sig(b32_process *p, const char *dll, uint16_t ordinal,
                                                      b32_callconv cc, const char *signature,
                                                      b32_host_fn fn, void *user);

/* A guest-callable address for a host function: store it in a guest
 * function-pointer table (an engine's import struct, a qsort comparator).
 * Returns 0 for a bad signature or when the thunk area is full. Callbacks
 * are never freed: they share a 256 KiB area with the import thunks, 16
 * bytes each, so make them once (at start-up), not per call. */
B32_API uint32_t b32_process_make_callback(b32_process *p, b32_callconv cc, const char *signature,
                                           b32_host_fn fn, void *user);

/* Calls a guest function (an export, or a function pointer the guest
 * handed out) with typed arguments. For a struct argument args[i].h points
 * at its bytes; for a struct result set ret->h to a buffer of its size
 * first. A variadic function is called with the actual argument types
 * spelled out. Everything else is as b32_process_call. */
B32_API b32_exit b32_process_call_sig(b32_process *p, uint32_t fn, b32_callconv cc, const char *signature,
                                      const b32_val *args, b32_val *ret, b32_exit_info *info);

/* Formats a guest printf-style format string with guest arguments starting
 * at va (a variadic host function's args[nargs].p, or a guest va_list),
 * with the rules of 32-bit msvcrt.dll. Writes at most size-1 bytes and a
 * terminator; returns the full length, or -1 when fmt is unreadable. */
B32_API int b32_process_format(b32_process *p, char *out, size_t size, uint32_t fmt, uint32_t va);

/* x87 register stack access for HLE functions that take or return values
 * there (as MSVC's _CIsin family does): push a double, or pop st(0). */
B32_API void   b32_cpu_fpu_push(b32_cpu *cpu, double v);
B32_API double b32_cpu_fpu_pop(b32_cpu *cpu);

/* ------------------------------------------------------------------------ */
/* Inside host functions: guest state the way Windows functions see it      */
/* ------------------------------------------------------------------------ */

/* For host functions the guest called (imports, callbacks). They act on the
 * calling guest thread.
 *
 * Ends the current run once the host function returns, with the given
 * reason (normally B32_EXIT_HOST); b32_process_call then returns it. */
B32_API void b32_process_request_exit(b32_process *p, b32_exit reason);

/* The calling guest thread's last-error value (TEB.LastErrorValue): what
 * GetLastError and WSAGetLastError return and SetLastError sets. */
B32_API void     b32_process_set_last_error(b32_process *p, uint32_t code);
B32_API uint32_t b32_process_get_last_error(b32_process *p);

/* Makes the guest fault as if the calling instruction had touched addr: a
 * page fault the guest's SEH handlers see, as when a real Windows
 * function is handed a bad pointer. Return from the host function right
 * after; its result is ignored. Only the first fault of a call counts. */
B32_API void b32_process_raise_fault(b32_process *p, uint32_t addr, int write);

/* Copies with the access check the real function would make: the pages
 * must be mapped and readable (or writable). On failure they raise the
 * fault (b32_process_raise_fault) and return B32_ERR_FAULT, so a host
 * function only has to return. Writes invalidate translated code they
 * overwrite. size 0 checks nothing and succeeds. */
B32_API b32_status b32_process_read(b32_process *p, uint32_t addr, void *dst, size_t size);
B32_API b32_status b32_process_write(b32_process *p, uint32_t addr, const void *src, size_t size);
/* The same for one little-endian value; reads give 0 after a fault. */
B32_API uint8_t    b32_process_read_u8(b32_process *p, uint32_t addr);
B32_API uint16_t   b32_process_read_u16(b32_process *p, uint32_t addr);
B32_API uint32_t   b32_process_read_u32(b32_process *p, uint32_t addr);
B32_API b32_status b32_process_write_u8(b32_process *p, uint32_t addr, uint8_t v);
B32_API b32_status b32_process_write_u16(b32_process *p, uint32_t addr, uint16_t v);
B32_API b32_status b32_process_write_u32(b32_process *p, uint32_t addr, uint32_t v);

/* ------------------------------------------------------------------------ */
/* Guest heap                                                               */
/* ------------------------------------------------------------------------ */

/* Allocates guest memory for data the host hands to the guest. Blocks are
 * 16-byte aligned; the bookkeeping lives on the host, so guest overruns
 * cannot corrupt it. The CRT's malloc and kernel32's HeapAlloc use the
 * same heap. All return 0 on failure. */
B32_API uint32_t b32_process_malloc(b32_process *p, uint32_t size);
B32_API uint32_t b32_process_calloc(b32_process *p, uint32_t size);   /* zeroed */
B32_API uint32_t b32_process_realloc(b32_process *p, uint32_t addr, uint32_t size);
B32_API void     b32_process_free(b32_process *p, uint32_t addr);
/* Copies a host string into a new guest block. */
B32_API uint32_t b32_process_strdup(b32_process *p, const char *s);
/* Host view of a guest string: NULL unless it is mapped up to and
 * including its terminator, and NULL for address 0. Valid until that
 * memory is unmapped. */
B32_API const char *b32_process_str(b32_process *p, uint32_t addr);

/* ------------------------------------------------------------------------ */
/* Names from before 1.0                                                    */
/* ------------------------------------------------------------------------ */

#ifndef BRIDGE32_NO_DEPRECATED
typedef b32_raw_fn  b32_hle_fn;
typedef b32_host_fn b32_bridge_fn;
#  define B32_CDECL    B32_CC_CDECL
#  define B32_STDCALL  B32_CC_STDCALL
#  define B32_THISCALL B32_CC_THISCALL
#  define B32_FASTCALL B32_CC_FASTCALL
#  define b32_process_last_error    b32_process_error_text
#  define b32_process_host_callback b32_process_make_callback
#  define b32_process_threaded      b32_process_is_threaded
#  define b32_format                b32_process_format
#endif

#ifdef __cplusplus
}
#endif

/* The built-in Windows layer has a header of its own. */
#include "win32.h"

#endif /* BRIDGE32_H */
