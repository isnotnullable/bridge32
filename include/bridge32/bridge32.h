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
    B32_ERR_UNSUPPORTED = -5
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
    B32_EXIT_SENTINEL     /* eip reached the sentinel address                  */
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

/* Runs until an exit. `budget` caps the instructions executed (0 means no
 * cap); the cap is checked between translated blocks, so a run may retire a
 * few more instructions than asked. Faults leave eip at the faulting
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
} b32_cpu_stats;

B32_API void b32_cpu_get_stats(const b32_cpu *cpu, b32_cpu_stats *out);

#ifdef __cplusplus
}
#endif

#endif /* BRIDGE32_H */
