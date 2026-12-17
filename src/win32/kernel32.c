/*
 * kernel32 (and the matching ntdll exports): errors, modules, heaps,
 * virtual memory, TLS, synchronisation for one thread, time, files,
 * the environment, code pages and strings.
 *
 * Written from Microsoft's public API documentation.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#include <ctype.h>
#include <errno.h>
#include <stdlib.h>
#include <sys/stat.h>
#include <time.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#  include <direct.h>
#  include <io.h>
#  define w32_mkdir(p) _mkdir(p)
#  define w32_ftruncate(f, n) _chsize_s(_fileno(f), (n))
#else
#  include <dirent.h>
#  include <unistd.h>
#  define w32_mkdir(p) mkdir((p), 0777)
#  define w32_ftruncate(f, n) ftruncate(fileno(f), (off_t)(n))
#endif

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

#define INVALID_HANDLE 0xFFFFFFFFu
#define STD_HANDLE(i)  (0x10u + 4u * (i))     /* stdin, stdout, stderr */

static b32_cpu *cpu_of(b32_win32 *w) { return w->p->cpu; }

static uint32_t teb32(b32_win32 *w, uint32_t off)
{
    uint32_t v = 0;
    b32_mem_read(w->p->mem, w->p->teb + off, &v, 4);
    return v;
}

static void teb_set(b32_win32 *w, uint32_t off, uint32_t v) { b32_mem_write(w->p->mem, w->p->teb + off, &v, 4); }

/* ---- errors and the process --------------------------------------------------- */

FN(k_GetLastError) { USE; r->u = teb32(w, TEB_LAST_ERROR); }
FN(k_SetLastError) { USE; w32_set_last_error(w, a[0].u); }
FN(k_SetErrorMode) { USE; r->u = 0; }
FN(k_GetCurrentProcess) { USE; r->u = 0xFFFFFFFFu; }
FN(k_GetCurrentProcessId) { USE; r->u = teb32(w, TEB_PID); }
FN(k_GetCurrentThreadId) { USE; r->u = teb32(w, TEB_TID); }

static void end_process(b32_win32 *w, uint32_t code, const char *how)
{
    b32_proc_error(w->p, "the guest called %s(%u)", how, (unsigned)code);
    b32_proc_kill_all(w->p);             /* the other threads end too */
    b32_cpu_request_exit(cpu_of(w), B32_EXIT_HOST);
}

FN(k_ExitProcess) { USE; end_process(w, a[0].u, "ExitProcess"); }
FN(k_TerminateProcess) { USE; end_process(w, a[1].u, "TerminateProcess"); r->i = 1; }
FN(k_FatalAppExitA)
{
    const char *s;
    USE;
    s = w32_str(w, a[1].p);
    b32_proc_error(p, "FatalAppExit: %s", s ? s : "?");
    b32_cpu_request_exit(cpu_of(w), B32_EXIT_HOST);
}
FN(k_DebugBreak) { USE; b32_proc_error(p, "the guest called DebugBreak"); b32_cpu_request_exit(cpu_of(w), B32_EXIT_HOST); }
FN(k_SetUnhandledExceptionFilter) { USE; r->u = w->uef; w->uef = a[0].p; }
FN(k_UnhandledExceptionFilter) { USE; r->i = 0; }
FN(k_IsDebuggerPresent) { USE; r->i = 0; }

FN(k_OutputDebugStringA)
{
    const char *s;
    USE;
    s = w32_str(w, a[0].p);
    if (!s) return;
    if (w->cfg.output) w->cfg.output(w->cfg.user, 0, s, strlen(s));
    else b32_proc_log(p, B32_LOG_INFO, "debug output: %s", s);
}

FN(k_OutputDebugStringW)
{
    char buf[1024];
    USE;
    if (!w32_wstr(w, a[0].p, buf, sizeof buf)) return;
    if (w->cfg.output) w->cfg.output(w->cfg.user, 0, buf, strlen(buf));
    else b32_proc_log(p, B32_LOG_INFO, "debug output: %s", buf);
}

/* ---- version and system ------------------------------------------------------------ */

/* Windows XP SP3, which every DLL of the period runs on. */
FN(k_GetVersion) { USE; r->u = 0x0A280105u; }

static int version_ex(b32_win32 *w, uint32_t at, int wide)
{
    uint32_t size = w32_rd32(w, at), need = wide ? 276u : 148u;
    uint8_t *q;
    if (size < need) { w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); return 0; }
    q = w32_wr(w, at, size > need + 8 ? need + 8 : size);
    if (!q) return 0;
    memset(q + 4, 0, (size > need + 8 ? need + 8 : size) - 4);
    q[4] = 5; q[8] = 1;                 /* 5.1 */
    q[12] = 0x28; q[13] = 0x0A;          /* build 2600 */
    q[16] = 2;                           /* VER_PLATFORM_WIN32_NT */
    if (wide) w32_put_wstr(w, at + 20, 128, "Service Pack 3");
    else memcpy(q + 20, "Service Pack 3", 15);
    if (size >= need + 8) q[need] = 3;   /* wServicePackMajor */
    return 1;
}
FN(k_GetVersionExA) { USE; r->i = version_ex(w, a[0].p, 0); }
FN(k_GetVersionExW) { USE; r->i = version_ex(w, a[0].p, 1); }

static void system_info(b32_win32 *w, uint32_t at)
{
    uint8_t *q = w32_wr(w, at, 36);
    uint32_t v;
    if (!q) return;
    memset(q, 0, 36);
    v = B32_PAGE_SIZE; memcpy(q + 4, &v, 4);
    v = 0x00010000u; memcpy(q + 8, &v, 4);
    v = 0x7FFEFFFFu; memcpy(q + 12, &v, 4);
    v = 1; memcpy(q + 16, &v, 4);        /* active processor mask */
    v = 1; memcpy(q + 20, &v, 4);        /* one processor: guest threads take turns */
    v = 586; memcpy(q + 24, &v, 4);
    v = 0x10000u; memcpy(q + 28, &v, 4);
    q[32] = 6;                           /* family 6 */
    q[34] = 0x0D; q[35] = 0x06;          /* model 13, stepping 6, as CPUID says */
}
FN(k_GetSystemInfo) { USE; system_info(w, a[0].p); }

FN(k_IsProcessorFeaturePresent)
{
    USE;
    switch (a[0].u) {
    case 2:  /* PF_COMPARE_EXCHANGE_DOUBLE */
    case 3:  /* PF_MMX_INSTRUCTIONS_AVAILABLE */
    case 6:  /* PF_XMMI_INSTRUCTIONS_AVAILABLE */
    case 8:  /* PF_RDTSC_INSTRUCTION_AVAILABLE */
    case 10: /* PF_XMMI64_INSTRUCTIONS_AVAILABLE */
        r->i = 1; break;
    default: r->i = 0; break;
    }
}

FN(k_GlobalMemoryStatus)
{
    uint8_t *q;
    uint32_t v[8] = { 32, 0, 0x40000000u, 0x30000000u, 0x80000000u, 0x70000000u, 0x7FFE0000u, 0x70000000u };
    USE;
    q = w32_wr(w, a[0].p, 32);
    if (q) memcpy(q, v, 32);
}

FN(k_GetComputerNameA)
{
    uint32_t n;
    uint8_t *q;
    USE;
    n = w32_rd32(w, a[1].p);
    if (n < 9) { w32_wr32(w, a[1].p, 9); w32_set_last_error(w, 111); r->i = 0; return; }
    q = w32_wr(w, a[0].p, 9);
    if (!q) return;
    memcpy(q, "BRIDGE32", 9);
    w32_wr32(w, a[1].p, 8);
    r->i = 1;
}

/* ---- modules -------------------------------------------------------------------------- */

static const char *base_name(const char *s)
{
    const char *b = s;
    for (; *s; s++) if (*s == '\\' || *s == '/' || *s == ':') b = s + 1;
    return b;
}

FN(k_GetModuleHandleA)
{
    const char *s;
    USE;
    if (!a[0].p) {
        /* there is no .exe: the first DLL loaded stands in for it */
        b32_module *m = p->modules;
        while (m && m->next) m = m->next;
        r->u = m ? m->base : 0;
        return;
    }
    s = w32_str(w, a[0].p);
    if (!s) return;
    r->u = w32_module_handle(w, base_name(s));
    if (!r->u) w32_set_last_error(w, W32_ERROR_MOD_NOT_FOUND);
}

FN(k_GetModuleHandleW)
{
    char buf[260];
    b32_val a2[1];
    USE;
    if (!a[0].p) { k_GetModuleHandleA(p, u, a, r); return; }
    if (!w32_wstr(w, a[0].p, buf, sizeof buf)) return;
    r->u = w32_module_handle(w, base_name(buf));
    if (!r->u) w32_set_last_error(w, W32_ERROR_MOD_NOT_FOUND);
    (void)a2;
}

/* GetModuleHandleExA/W(flags, name, HMODULE *out) */
FN(k_GetModuleHandleExA)
{
    b32_val a1[1], res;
    USE;
    if (a[0].u & 4) {           /* GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS */
        b32_module *m;
        res.u = 0;
        for (m = p->modules; m; m = m->next)
            if (a[1].p - m->base < m->size) res.u = m->base;
    } else {
        a1[0] = a[1];
        k_GetModuleHandleA(p, u, a1, &res);
    }
    if (a[2].p) w32_wr32(w, a[2].p, res.u);
    r->i = res.u != 0;
}

FN(k_GetModuleHandleExW)
{
    b32_val a1[1], res;
    USE;
    if (a[0].u & 4) { k_GetModuleHandleExA(p, u, a, r); return; }
    a1[0] = a[1];
    k_GetModuleHandleW(p, u, a1, &res);
    if (a[2].p) w32_wr32(w, a[2].p, res.u);
    r->i = res.u != 0;
}

static const char *module_path(b32_win32 *w, uint32_t h, char *buf, size_t size)
{
    b32_module *m;
    w32_fakemod *f;
    for (m = w->p->modules; m; m = m->next) {
        if (m->base == h || (!h && !m->next)) {
            snprintf(buf, size, "%s\\%s%s", w->guest_dir, m->name,
                     strchr(m->name, '.') ? "" : ".dll");
            return buf;
        }
    }
    for (f = w->fakemods; f; f = f->next) {
        if (f->base == h) { snprintf(buf, size, "C:\\WINDOWS\\system32\\%s.dll", f->key); return buf; }
    }
    if (!h) { snprintf(buf, size, "%s\\bridge32.exe", w->guest_dir); return buf; }
    return NULL;
}

FN(k_GetModuleFileNameA)
{
    char buf[600];
    const char *s;
    uint32_t n, len;
    uint8_t *q;
    USE;
    s = module_path(w, a[0].u, buf, sizeof buf);
    if (!s) { w32_set_last_error(w, W32_ERROR_MOD_NOT_FOUND); r->u = 0; return; }
    n = a[2].u;
    if (!n) { r->u = 0; return; }
    len = (uint32_t)strlen(s);
    if (len + 1 > n) {
        q = w32_wr(w, a[1].p, n);
        if (!q) return;
        memcpy(q, s, n - 1);
        q[n - 1] = 0;
        w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER);
        r->u = n;
        return;
    }
    q = w32_wr(w, a[1].p, len + 1);
    if (!q) return;
    memcpy(q, s, len + 1);
    r->u = len;
}

FN(k_GetModuleFileNameW)
{
    char buf[600];
    const char *s;
    USE;
    s = module_path(w, a[0].u, buf, sizeof buf);
    if (!s) { w32_set_last_error(w, W32_ERROR_MOD_NOT_FOUND); r->u = 0; return; }
    if (!a[2].u) { r->u = 0; return; }
    if (!w32_put_wstr(w, a[1].p, a[2].u, s)) return;
    r->u = (uint32_t)strlen(s) < a[2].u ? (uint32_t)strlen(s) : a[2].u;
    if (strlen(s) + 1 > a[2].u) w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER);
}

static uint32_t load_library(b32_win32 *w, const char *name)
{
    const char *bn = base_name(name);
    uint32_t h = w32_module_handle(w, bn);
    b32_process *p = w->p;
    if (h) return h;
    if (p->cfg.find_dll) {
        const void *data = NULL;
        size_t size = 0;
        if (p->cfg.find_dll(p->cfg.user, bn, &data, &size) && data) {
            b32_module *m = NULL;
            b32_status s;
            b32_proc_log(p, B32_LOG_INFO, "LoadLibrary: loading %s", bn);
            s = b32_pe_load(p, bn, data, size, 0, &m);
            if (p->cfg.release_dll) p->cfg.release_dll(p->cfg.user, data);
            if (s == B32_OK && m) return m->base;
        }
    }
    /* newer C runtimes probe for API sets and kernelbase, and cope */
    b32_proc_log(p, (!strncmp(bn, "api-ms-win-", 11) || !strncmp(bn, "kernelbase", 10)) ? B32_LOG_INFO : B32_LOG_WARN,
                 "LoadLibrary(\"%s\") failed", name);
    w32_set_last_error(w, W32_ERROR_MOD_NOT_FOUND);
    return 0;
}

FN(k_LoadLibraryA) { const char *s; USE; s = w32_str(w, a[0].p); if (s) r->u = load_library(w, s); }
FN(k_LoadLibraryW) { char buf[260]; USE; if (w32_wstr(w, a[0].p, buf, sizeof buf)) r->u = load_library(w, buf); }
FN(k_LoadLibraryExA)
{
    const char *s;
    USE;
    s = w32_str(w, a[0].p);
    if (!s) return;
    /* LOAD_LIBRARY_AS_DATAFILE and friends still load the image */
    r->u = load_library(w, s);
}
FN(k_LoadLibraryExW) { char buf[260]; USE; if (w32_wstr(w, a[0].p, buf, sizeof buf)) r->u = load_library(w, buf); }
FN(k_FreeLibrary) { USE; r->i = 1; }   /* modules stay loaded */
FN(k_DisableThreadLibraryCalls)
{
    b32_module *m;
    USE;
    for (m = p->modules; m; m = m->next) if (m->base == a[0].u) m->no_thread_calls = 1;
    r->i = 1;
}

FN(k_GetProcAddress)
{
    USE;
    if (a[1].p < 0x10000u) r->u = w32_proc_address(w, a[0].u, NULL, (uint16_t)a[1].p);
    else {
        const char *s = w32_str(w, a[1].p);
        if (!s) return;
        r->u = w32_proc_address(w, a[0].u, s, 0);
    }
    if (!r->u) w32_set_last_error(w, W32_ERROR_PROC_NOT_FOUND);
}

/* ---- heaps ------------------------------------------------------------------------------- */

#define W_HEAP_ZERO_MEMORY 0x08u
#define W_HEAP_REALLOC_IN_PLACE_ONLY 0x10u

static int heap_id(b32_win32 *w, uint32_t h, unsigned *id)
{
    w32_handle *e = w32_handle_get(w, h, H_HEAP);
    if (!e) return 0;
    *id = e->u.heap;
    return 1;
}

FN(k_GetProcessHeap) { USE; r->u = w->process_heap; }

FN(k_HeapCreate)
{
    uint32_t h;
    USE;
    h = w32_handle_new(w, H_HEAP);
    if (!h) { w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY); return; }
    w32_handle_get(w, h, H_HEAP)->u.heap = (unsigned)w->next_heap++;
    r->u = h;
}

FN(k_HeapDestroy)
{
    USE;
    if (a[0].u == w->process_heap || !w32_handle_get(w, a[0].u, H_HEAP)) { r->i = 0; return; }
    w32_handle_close(w, a[0].u);
    r->i = 1;
}

FN(k_HeapAlloc)
{
    unsigned id;
    USE;
    if (!heap_id(w, a[0].u, &id)) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    r->u = b32_heap_alloc(p, a[2].u, id, (a[1].u & W_HEAP_ZERO_MEMORY) != 0);
    if (!r->u) w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY);
}

FN(k_HeapReAlloc)
{
    unsigned id;
    long long old;
    USE;
    if (!heap_id(w, a[0].u, &id)) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    old = b32_heap_size(p, a[2].p);
    if (old < 0) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    if ((a[1].u & W_HEAP_REALLOC_IN_PLACE_ONLY) && a[3].u > (uint32_t)old) { w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY); return; }
    r->u = b32_heap_realloc(p, a[2].p, a[3].u, id, (a[1].u & W_HEAP_ZERO_MEMORY) != 0);
    if (!r->u) w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY);
}

FN(k_HeapFree) { USE; r->i = b32_heap_free(p, a[2].p); if (!r->i) w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); }
FN(k_HeapSize)
{
    long long n;
    USE;
    n = b32_heap_size(p, a[2].p);
    r->u = n < 0 ? 0xFFFFFFFFu : (uint32_t)n;
}
FN(k_HeapValidate) { USE; r->i = !a[2].p || b32_heap_size(p, a[2].p) >= 0; }
FN(k_HeapCompact) { USE; r->u = 0x10000; }
FN(k_ReturnTrue) { USE; r->i = 1; }
FN(k_ReturnZero) { USE; r->u = 0; }

/* GlobalAlloc/LocalAlloc: no moveable memory; a handle is the pointer. */
#define W_GMEM_ZEROINIT 0x40u
FN(k_GlobalAlloc) { USE; r->u = b32_heap_alloc(p, a[1].u, 0, (a[0].u & W_GMEM_ZEROINIT) != 0); if (!r->u) w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY); }
FN(k_GlobalFree) { USE; r->u = (!a[0].p || b32_heap_free(p, a[0].p)) ? 0 : a[0].p; }
FN(k_GlobalReAlloc) { USE; r->u = b32_heap_realloc(p, a[0].p, a[1].u, 0, (a[2].u & W_GMEM_ZEROINIT) != 0); }
FN(k_GlobalSize) { long long n; USE; n = b32_heap_size(p, a[0].p); r->u = n < 0 ? 0 : (uint32_t)n; }
FN(k_GlobalLock) { USE; r->u = a[0].p; }

/* ---- virtual memory ---------------------------------------------------------------------- */

#define W_MEM_COMMIT   0x1000u
#define W_MEM_RESERVE  0x2000u
#define W_MEM_DECOMMIT 0x4000u
#define W_MEM_RELEASE  0x8000u
#define W_MEM_FREE     0x10000u
#define W_MEM_PRIVATE  0x20000u
#define W_MEM_IMAGE    0x1000000u

static int prot_from_win(uint32_t wp)
{
    switch (wp & 0xFF) {
    case 0x01: return B32_PROT_NONE;
    case 0x02: return B32_PROT_READ;
    case 0x04: case 0x08: return B32_PROT_RW;
    case 0x10: case 0x20: return B32_PROT_RX;
    case 0x40: case 0x80: return B32_PROT_RWX;
    default: return -1;
    }
}

static uint32_t prot_to_win(int prot)
{
    switch (prot) {
    case B32_PROT_READ: return 0x02;
    case B32_PROT_RW: return 0x04;
    case B32_PROT_EXEC: case B32_PROT_RX: return 0x20;
    case B32_PROT_RWX: case B32_PROT_WRITE | B32_PROT_EXEC: return 0x40;
    case B32_PROT_WRITE: return 0x04;
    default: return 0x01;
    }
}

/* Reserved-but-uncommitted pages are mapped with no access; this bitmap
 * tells them from committed no-access pages. One bit per page. */
static uint8_t *reserved_bits(b32_win32 *w)
{
    if (!w->reserved) w->reserved = (uint8_t *)calloc(B32_NUM_PAGES / 8, 1);
    return w->reserved;
}
static int is_reserved(b32_win32 *w, uint32_t pg) { uint8_t *b = reserved_bits(w); return b && (b[pg >> 3] >> (pg & 7)) & 1; }
static void set_reserved(b32_win32 *w, uint32_t pg, int on)
{
    uint8_t *b = reserved_bits(w);
    if (!b) return;
    if (on) b[pg >> 3] |= (uint8_t)(1u << (pg & 7));
    else b[pg >> 3] &= (uint8_t)~(1u << (pg & 7));
}


FN(k_VirtualAlloc)
{
    uint32_t addr = a[0].p, size = a[1].u, type = a[2].u, pg;
    int prot = prot_from_win(a[3].u);
    USE;
    if (!size || prot < 0 || !(type & (W_MEM_COMMIT | W_MEM_RESERVE))) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    if (addr && !(type & W_MEM_RESERVE)) {
        /* commit inside an existing reservation */
        uint32_t lo = addr & ~(B32_PAGE_SIZE - 1);
        uint32_t hi = (uint32_t)(((uint64_t)addr + size + B32_PAGE_SIZE - 1) & ~(uint64_t)(B32_PAGE_SIZE - 1));
        for (pg = lo >> 12; pg < hi >> 12; pg++)
            if (b32_mem_query(p->mem, pg << 12) < 0) { w32_set_last_error(w, W32_ERROR_INVALID_ADDRESS); return; }
        for (pg = lo >> 12; pg < hi >> 12; pg++) {
            if (is_reserved(w, pg)) set_reserved(w, pg, 0);
        }
        b32_mem_protect(p->mem, lo, hi - lo, prot);
        r->u = lo;
        return;
    }
    size = (size + B32_PAGE_SIZE - 1) & ~(B32_PAGE_SIZE - 1);
    if (addr) {
        addr &= ~0xFFFFu;
        if (b32_mem_map(p->mem, addr, size, (type & W_MEM_COMMIT) ? prot : B32_PROT_NONE) != B32_OK) {
            w32_set_last_error(w, W32_ERROR_INVALID_ADDRESS);
            return;
        }
    } else {
        uint32_t want = (size + 0xFFFFu) & ~0xFFFFu;
        addr = b32_mem_find_free(p->mem, 0x00400000u, want);
        if (addr) addr = (addr + 0xFFFFu) & ~0xFFFFu;
        while (addr && b32_mem_query(p->mem, addr) >= 0) addr = b32_mem_find_free(p->mem, addr + 0x10000u, want);
        if (!addr || b32_mem_map(p->mem, addr, size, (type & W_MEM_COMMIT) ? prot : B32_PROT_NONE) != B32_OK) {
            w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY);
            return;
        }
    }
    if (!(type & W_MEM_COMMIT))
        for (pg = addr >> 12; pg < (addr + size) >> 12; pg++) set_reserved(w, pg, 1);
    {
        vregion *v = (vregion *)calloc(1, sizeof *v);
        if (v) { v->base = addr; v->size = size; v->next = w->vregions; w->vregions = v; }
    }
    r->u = addr;
}

FN(k_VirtualFree)
{
    uint32_t addr = a[0].p, size = a[1].u, pg;
    USE;
    if (a[2].u & W_MEM_RELEASE) {
        vregion **pp, *v;
        for (pp = &w->vregions; (v = *pp) != NULL; pp = &v->next) {
            if (v->base == addr) {
                for (pg = addr >> 12; pg < (addr + v->size) >> 12; pg++) set_reserved(w, pg, 0);
                b32_mem_unmap(p->mem, addr, v->size);
                *pp = v->next;
                free(v);
                r->i = 1;
                return;
            }
        }
        w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER);
        return;
    }
    if (a[2].u & W_MEM_DECOMMIT) {
        uint32_t lo = addr & ~(B32_PAGE_SIZE - 1), hi = (addr + size + B32_PAGE_SIZE - 1) & ~(B32_PAGE_SIZE - 1);
        if (b32_mem_unmap(p->mem, lo, hi - lo) != B32_OK || b32_mem_map(p->mem, lo, hi - lo, B32_PROT_NONE) != B32_OK) {
            w32_set_last_error(w, W32_ERROR_INVALID_ADDRESS);
            return;
        }
        for (pg = lo >> 12; pg < hi >> 12; pg++) set_reserved(w, pg, 1);
        r->i = 1;
        return;
    }
    w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER);
}

FN(k_VirtualProtect)
{
    uint32_t lo = a[0].p & ~(B32_PAGE_SIZE - 1), hi;
    int prot = prot_from_win(a[2].u), old;
    USE;
    hi = (uint32_t)(((uint64_t)a[0].p + a[1].u + B32_PAGE_SIZE - 1) & ~(uint64_t)(B32_PAGE_SIZE - 1));
    old = b32_mem_query(p->mem, lo);
    if (prot < 0 || old < 0 || hi <= lo || b32_mem_protect(p->mem, lo, hi - lo, prot) != B32_OK) {
        w32_set_last_error(w, prot < 0 ? W32_ERROR_INVALID_PARAMETER : W32_ERROR_INVALID_ADDRESS);
        return;
    }
    if (a[3].p) w32_wr32(w, a[3].p, prot_to_win(old));
    r->i = 1;
}

FN(k_VirtualQuery)
{
    uint32_t pg = a[0].p >> 12, start = pg, end = pg, v[7];
    int prot;
    b32_module *m;
    uint8_t *q;
    USE;
    if (a[2].u < 28) { w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); return; }
    prot = b32_mem_query(p->mem, pg << 12);
    while (start > 0 && b32_mem_query(p->mem, (start - 1) << 12) == prot && is_reserved(w, start - 1) == is_reserved(w, pg)) start--;
    while (end + 1 < B32_NUM_PAGES && b32_mem_query(p->mem, (end + 1) << 12) == prot && is_reserved(w, end + 1) == is_reserved(w, pg)) end++;
    v[0] = pg << 12;                          /* BaseAddress (of the page) */
    v[1] = prot < 0 ? 0 : start << 12;         /* AllocationBase */
    v[2] = prot < 0 ? 0 : prot_to_win(prot);   /* AllocationProtect */
    v[3] = (end + 1 - pg) << 12;               /* RegionSize from BaseAddress */
    v[4] = prot < 0 ? W_MEM_FREE : is_reserved(w, pg) ? W_MEM_RESERVE : W_MEM_COMMIT;
    v[5] = prot < 0 || is_reserved(w, pg) ? 0 : prot_to_win(prot);
    v[6] = prot < 0 ? 0 : W_MEM_PRIVATE;
    for (m = p->modules; m; m = m->next) {
        if ((pg << 12) - m->base < m->size) { v[1] = m->base; v[2] = 0x80; v[6] = W_MEM_IMAGE; }
    }
    q = w32_wr(w, a[1].p, 28);
    if (!q) return;
    memcpy(q, v, 28);
    r->u = 28;
}

static int range_has(b32_win32 *w, uint32_t a0, uint32_t n, int need)
{
    uint64_t at;
    if (!n) return 1;
    for (at = a0 & ~(uint64_t)0xFFF; at < (uint64_t)a0 + n; at += B32_PAGE_SIZE) {
        int pr = at > 0xFFFFFFFFu ? -1 : b32_mem_query(w->p->mem, (uint32_t)at);
        if (pr < 0 || (pr & need) != need) return 0;
    }
    return 1;
}
FN(k_IsBadReadPtr) { USE; r->i = !range_has(w, a[0].p, a[1].u, B32_PROT_READ); }
FN(k_IsBadWritePtr) { USE; r->i = !range_has(w, a[0].p, a[1].u, B32_PROT_WRITE); }
FN(k_IsBadCodePtr) { USE; r->i = !range_has(w, a[0].p, 1, B32_PROT_READ); }
FN(k_IsBadStringPtrA)
{
    uint32_t i;
    USE;
    for (i = 0; i < a[1].u; i++) {
        uint8_t c;
        if (!range_has(w, a[0].p + i, 1, B32_PROT_READ)) { r->i = 1; return; }
        b32_mem_read(p->mem, a[0].p + i, &c, 1);
        if (!c) break;
    }
    r->i = 0;
}

/* ---- TLS and fibre-local storage (one thread: the same slots) ------------------------------ */

static void wr_teb_of(b32_win32 *w, b32_thread *t, uint32_t off, uint32_t v)
{
    if (t->teb) b32_mem_write(w->p->mem, t->teb + off, &v, 4);
}

FN(k_TlsAlloc)
{
    unsigned i;
    USE;
    for (i = 0; i < W32_TLS_SLOTS; i++) {
        uint32_t *bits = i < 32 ? &w->tls_used : &w->tls_used_hi;
        if (!(*bits & (1u << (i & 31)))) {
            *bits |= 1u << (i & 31);
            b32_thread *t;
            teb_set(w, W32_TEB_TLS + 4 * i, 0);
            /* a new slot is empty in every thread */
            wr_teb_of(w, &p->main_thread, W32_TEB_TLS + 4 * i, 0);
            for (t = p->threads; t; t = t->next) wr_teb_of(w, t, W32_TEB_TLS + 4 * i, 0);
            r->u = i;
            return;
        }
    }
    w32_set_last_error(w, W32_ERROR_NO_MORE_ITEMS);
    r->u = 0xFFFFFFFFu;
}
FN(k_TlsFree)
{
    USE;
    if (a[0].u >= W32_TLS_SLOTS) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    if (a[0].u < 32) w->tls_used &= ~(1u << a[0].u); else w->tls_used_hi &= ~(1u << (a[0].u - 32));
    r->i = 1;
}
FN(k_TlsGetValue)
{
    USE;
    if (a[0].u >= W32_TLS_SLOTS) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    r->u = teb32(w, W32_TEB_TLS + 4 * a[0].u);
    w32_set_last_error(w, 0);
}
FN(k_TlsSetValue)
{
    USE;
    if (a[0].u >= W32_TLS_SLOTS) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    teb_set(w, W32_TEB_TLS + 4 * a[0].u, a[1].u);
    r->i = 1;
}

/* ---- interlocked operations (an instruction and a built-in function are atomic: see loader/thread.c) ---- */

FN(k_InterlockedIncrement) { uint32_t v; USE; v = w32_rd32(w, a[0].p) + 1; w32_wr32(w, a[0].p, v); r->u = v; }
FN(k_InterlockedDecrement) { uint32_t v; USE; v = w32_rd32(w, a[0].p) - 1; w32_wr32(w, a[0].p, v); r->u = v; }
FN(k_InterlockedExchange) { USE; r->u = w32_rd32(w, a[0].p); w32_wr32(w, a[0].p, a[1].u); }
FN(k_InterlockedExchangeAdd) { USE; r->u = w32_rd32(w, a[0].p); w32_wr32(w, a[0].p, r->u + a[1].u); }
FN(k_InterlockedCompareExchange)
{
    USE;
    r->u = w32_rd32(w, a[0].p);
    if (r->u == a[2].u) w32_wr32(w, a[0].p, a[1].u);
}
/* SLIST_HEADER: the first word points at the first entry */
FN(k_InitializeSListHead) { uint8_t *q; USE; q = w32_wr(w, a[0].p, 8); if (q) memset(q, 0, 8); }
FN(k_InterlockedFlushSList) { USE; r->u = w32_rd32(w, a[0].p); w32_wr32(w, a[0].p, 0); w32_wr32(w, a[0].p + 4, 0); }
FN(k_InterlockedPushEntrySList)
{
    USE;
    r->u = w32_rd32(w, a[0].p);
    w32_wr32(w, a[1].p, r->u);
    w32_wr32(w, a[0].p, a[1].p);
}
FN(k_InterlockedPopEntrySList)
{
    USE;
    r->u = w32_rd32(w, a[0].p);
    if (r->u) w32_wr32(w, a[0].p, w32_rd32(w, r->u));
}


FN(k_CloseHandle)
{
    USE;
    if (a[0].u >= STD_HANDLE(0) && a[0].u <= STD_HANDLE(2)) { r->i = 1; return; }
    if (!w32_handle_get(w, a[0].u, H_FREE)) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    w32_handle_close(w, a[0].u);
    r->i = 1;
}

FN(k_EncodePointer) { USE; r->u = a[0].u; }

/* ---- time ---------------------------------------------------------------------------------------- */

#define FILETIME_1970 116444736000000000ull     /* 100 ns units from 1601 to 1970 */

uint64_t w32_ticks_us(b32_win32 *w);
uint64_t w32_ticks_us(b32_win32 *w)
{
    if (w->cfg.ticks_us) return w->cfg.ticks_us(w->cfg.user);
#ifdef _WIN32
    {
        LARGE_INTEGER c, f;
        QueryPerformanceCounter(&c);
        QueryPerformanceFrequency(&f);
        return (uint64_t)((double)c.QuadPart * 1e6 / (double)f.QuadPart);
    }
#else
    {
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
    }
#endif
}

FN(k_GetTickCount) { USE; r->u = (uint32_t)(w32_ticks_us(w) / 1000u); }
FN(k_GetTickCount64) { USE; r->ul = w32_ticks_us(w) / 1000u; }
FN(k_QueryPerformanceCounter)
{
    uint64_t t;
    uint8_t *q;
    USE;
    t = w32_ticks_us(w) * 10u;          /* a 10 MHz counter, as on Windows 10 */
    q = w32_wr(w, a[0].p, 8);
    if (q) { memcpy(q, &t, 8); r->i = 1; }
}
FN(k_QueryPerformanceFrequency)
{
    uint64_t f = 10000000u;
    uint8_t *q;
    USE;
    q = w32_wr(w, a[0].p, 8);
    if (q) { memcpy(q, &f, 8); r->i = 1; }
}

static void put64(b32_win32 *w, uint32_t at, uint64_t v)
{
    uint8_t *q = w32_wr(w, at, 8);
    if (q) memcpy(q, &v, 8);
}
static uint64_t get64(b32_win32 *w, uint32_t at)
{
    uint8_t *q = w32_rd(w, at, 8);
    uint64_t v = 0;
    if (q) memcpy(&v, q, 8);
    return v;
}

FN(k_GetSystemTimeAsFileTime) { USE; put64(w, a[0].p, w32_now_us(w) * 10u + FILETIME_1970); }

/* Civil dates from day counts (days since 1970-01-01), proleptic Gregorian. */
void w32_civil(int64_t days, int *y, int *m, int *d);
int64_t w32_days(int y, int m, int d);

void w32_civil(int64_t days, int *y, int *m, int *d)
{
    int64_t z = days + 719468, era = (z >= 0 ? z : z - 146096) / 146097;
    int64_t doe = z - era * 146097;
    int64_t yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    int64_t mp = (5 * doy + 2) / 153;
    *d = (int)(doy - (153 * mp + 2) / 5 + 1);
    *m = (int)(mp < 10 ? mp + 3 : mp - 9);
    *y = (int)(yoe + era * 400 + (*m <= 2));
}

int64_t w32_days(int y, int m, int d)
{
    int64_t yy = y - (m <= 2), era = (yy >= 0 ? yy : yy - 399) / 400;
    int64_t yoe = yy - era * 400;
    int64_t doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    int64_t doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + doe - 719468;
}

/* Seconds east of UTC on the host at time t (seconds since 1970). */
long w32_tz_offset(int64_t t);
long w32_tz_offset(int64_t t)
{
    time_t tt = (time_t)t;
    struct tm lt, gt;
#ifdef _WIN32
    if (localtime_s(&lt, &tt) || gmtime_s(&gt, &tt)) return 0;
#else
    if (!localtime_r(&tt, &lt) || !gmtime_r(&tt, &gt)) return 0;
#endif
    lt.tm_isdst = 0;
    {
        int64_t ld = w32_days(lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday) * 86400 + lt.tm_hour * 3600 + lt.tm_min * 60 + lt.tm_sec;
        int64_t gd = w32_days(gt.tm_year + 1900, gt.tm_mon + 1, gt.tm_mday) * 86400 + gt.tm_hour * 3600 + gt.tm_min * 60 + gt.tm_sec;
        return (long)(ld - gd);
    }
}

/* FILETIME (100 ns since 1601) to SYSTEMTIME */
static int put_systemtime(b32_win32 *w, uint32_t at, uint64_t ft)
{
    uint16_t st[8];
    uint64_t t100 = ft;
    int64_t secs = (int64_t)(t100 / 10000000u) - 11644473600ll;
    int64_t days = secs >= 0 ? secs / 86400 : -((-secs + 86399) / 86400);
    int64_t rem = secs - days * 86400;
    int y, m, d;
    uint8_t *q;
    w32_civil(days, &y, &m, &d);
    st[0] = (uint16_t)y; st[1] = (uint16_t)m;
    st[2] = (uint16_t)((days + 4) % 7 < 0 ? (days + 4) % 7 + 7 : (days + 4) % 7);   /* 1970-01-01 was a Thursday */
    st[3] = (uint16_t)d;
    st[4] = (uint16_t)(rem / 3600); st[5] = (uint16_t)(rem / 60 % 60); st[6] = (uint16_t)(rem % 60);
    st[7] = (uint16_t)(t100 / 10000u % 1000u);
    q = w32_wr(w, at, 16);
    if (!q) return 0;
    memcpy(q, st, 16);
    return 1;
}

static int get_systemtime(b32_win32 *w, uint32_t at, uint64_t *ft)
{
    uint16_t st[8];
    uint8_t *q = w32_rd(w, at, 16);
    int64_t secs;
    if (!q) return 0;
    memcpy(st, q, 16);
    if (st[1] < 1 || st[1] > 12 || st[3] < 1 || st[3] > 31 || st[4] > 23 || st[5] > 59 || st[6] > 59 || st[7] > 999 || st[0] < 1601)
        return 0;
    secs = w32_days(st[0], st[1], st[3]) * 86400 + st[4] * 3600 + st[5] * 60 + st[6];
    *ft = (uint64_t)(secs + 11644473600ll) * 10000000u + (uint64_t)st[7] * 10000u;
    return 1;
}

FN(k_GetSystemTime) { USE; put_systemtime(w, a[0].p, w32_now_us(w) * 10u + FILETIME_1970); }
FN(k_GetLocalTime)
{
    uint64_t us;
    USE;
    us = w32_now_us(w);
    put_systemtime(w, a[0].p, (uint64_t)((int64_t)us * 10 + (int64_t)w32_tz_offset((int64_t)(us / 1000000u)) * 10000000) + FILETIME_1970);
}
FN(k_FileTimeToSystemTime) { USE; r->i = put_systemtime(w, a[1].p, get64(w, a[0].p)); }
FN(k_SystemTimeToFileTime) { uint64_t ft; USE; if (get_systemtime(w, a[0].p, &ft)) { put64(w, a[1].p, ft); r->i = 1; } }
FN(k_FileTimeToLocalFileTime)
{
    uint64_t ft;
    USE;
    ft = get64(w, a[0].p);
    put64(w, a[1].p, ft + (uint64_t)((int64_t)w32_tz_offset((int64_t)(ft / 10000000u) - 11644473600ll) * 10000000));
    r->i = 1;
}
FN(k_LocalFileTimeToFileTime)
{
    uint64_t ft;
    USE;
    ft = get64(w, a[0].p);
    put64(w, a[1].p, ft - (uint64_t)((int64_t)w32_tz_offset((int64_t)(ft / 10000000u) - 11644473600ll) * 10000000));
    r->i = 1;
}
FN(k_CompareFileTime)
{
    uint64_t x, y;
    USE;
    x = get64(w, a[0].p);
    y = get64(w, a[1].p);
    r->i = x < y ? -1 : x > y;
}
FN(k_GetTimeZoneInformation)
{
    uint8_t *q;
    int32_t bias;
    USE;
    q = w32_wr(w, a[0].p, 172);
    if (!q) return;
    memset(q, 0, 172);
    bias = (int32_t)(-w32_tz_offset((int64_t)(w32_now_us(w) / 1000000u)) / 60);
    memcpy(q, &bias, 4);
    r->u = 0;    /* TIME_ZONE_ID_UNKNOWN: no daylight rules */
}

/* ---- the environment and start-up ------------------------------------------------------------------ */

FN(k_GetCommandLineA) { USE; r->u = w->cmdline_a; }
FN(k_GetCommandLineW) { USE; r->u = w->cmdline_w; }
FN(k_GetEnvironmentStrings) { USE; r->u = w->env_a; }
FN(k_GetEnvironmentStringsW) { USE; r->u = w->env_w; }
FN(k_GetEnvironmentVariableA) { USE; w32_set_last_error(w, W32_ERROR_ENVVAR_NOT_FOUND); r->u = 0; }
FN(k_SetEnvironmentVariableA) { USE; r->i = 1; }

FN(k_GetStartupInfoA)
{
    uint8_t *q;
    uint32_t v;
    USE;
    q = w32_wr(w, a[0].p, 68);
    if (!q) return;
    memset(q, 0, 68);
    v = 68; memcpy(q, &v, 4);
    v = INVALID_HANDLE; memcpy(q + 56, &v, 4); memcpy(q + 60, &v, 4); memcpy(q + 64, &v, 4);
}

FN(k_GetStdHandle)
{
    USE;
    switch (a[0].u) {
    case 0xFFFFFFF6u: r->u = STD_HANDLE(0); break;   /* STD_INPUT_HANDLE  */
    case 0xFFFFFFF5u: r->u = STD_HANDLE(1); break;   /* STD_OUTPUT_HANDLE */
    case 0xFFFFFFF4u: r->u = STD_HANDLE(2); break;   /* STD_ERROR_HANDLE  */
    default: r->u = INVALID_HANDLE; w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); break;
    }
}

static w32_file *file_of(b32_win32 *w, uint32_t h)
{
    w32_handle *e;
    if (h >= STD_HANDLE(0) && h <= STD_HANDLE(2) && !((h - STD_HANDLE(0)) & 3)) return &w->std_files[(h - STD_HANDLE(0)) / 4];
    e = w32_handle_get(w, h, H_FILE);
    return e ? e->u.file : NULL;
}

FN(k_GetFileType)
{
    w32_file *f;
    USE;
    f = file_of(w, a[0].u);
    r->u = !f ? 0 : f->std ? 2 : 1;      /* FILE_TYPE_CHAR / FILE_TYPE_DISK */
}
FN(k_SetHandleCount) { USE; r->u = a[0].u; }
FN(k_GetConsoleMode) { USE; w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); r->i = 0; }
FN(k_GetConsoleCP) { USE; r->u = 437; }

FN(k_WriteConsoleA)
{
    w32_file *f;
    uint8_t *q;
    USE;
    f = file_of(w, a[0].u);
    q = w32_rd(w, a[1].p, a[2].u);
    if (!f || !q) return;
    w32_file_write(w, f, q, a[2].u);
    if (a[3].p) w32_wr32(w, a[3].p, a[2].u);
    r->i = 1;
}
FN(k_WriteConsoleW)
{
    w32_file *f;
    uint8_t *q;
    char *buf;
    uint32_t i;
    USE;
    f = file_of(w, a[0].u);
    q = w32_rd(w, a[1].p, 2 * a[2].u);
    if (!f || !q) return;
    buf = (char *)malloc(a[2].u + 1);
    if (!buf) return;
    for (i = 0; i < a[2].u; i++) buf[i] = q[2 * i + 1] ? '?' : (char)q[2 * i];
    w32_file_write(w, f, buf, a[2].u);
    free(buf);
    if (a[3].p) w32_wr32(w, a[3].p, a[2].u);
    r->i = 1;
}

/* ---- files ------------------------------------------------------------------------------------------- */

#define W_GENERIC_READ  0x80000000u
#define W_GENERIC_WRITE 0x40000000u

static int host_exists(const char *path, int *is_dir)
{
    struct stat st;
    if (stat(path, &st) != 0) return 0;
    if (is_dir) *is_dir = W32_ISDIR(st.st_mode);
    return 1;
}

static uint32_t create_file(b32_win32 *w, const char *name, uint32_t access, uint32_t disp, uint32_t flags)
{
    char host[1300];
    int writing = (access & (W_GENERIC_WRITE | 0x2u | 0x4u | 0x10000000u)) != 0 || disp == 1 || disp == 2 || disp == 5;
    int exists, is_dir = 0;
    const char *mode;
    w32_file *f;
    uint32_t h;
    if (!w32_map_path(w, name, host, sizeof host, writing)) return INVALID_HANDLE;
    exists = host_exists(host, &is_dir);
    if (is_dir) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return INVALID_HANDLE; }
    switch (disp) {
    case 1: if (exists) { w32_set_last_error(w, W32_ERROR_FILE_EXISTS); return INVALID_HANDLE; } mode = "w+b"; break;
    case 2: mode = "w+b"; break;
    case 3: if (!exists) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; } mode = writing ? "r+b" : "rb"; break;
    case 4: mode = exists ? (writing ? "r+b" : "rb") : "w+b"; break;
    case 5: if (!exists) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return INVALID_HANDLE; } mode = "w+b"; break;
    default: w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return INVALID_HANDLE;
    }
    f = w32_file_open(w, host, mode);
    if (!f) { w32_set_last_error(w, errno == ENOENT ? W32_ERROR_PATH_NOT_FOUND : W32_ERROR_ACCESS_DENIED); return INVALID_HANDLE; }
    if (flags & 0x04000000u) {      /* FILE_FLAG_DELETE_ON_CLOSE */
        size_t n = strlen(host) + 1;
        f->unlink_path = (char *)malloc(n);
        if (f->unlink_path) memcpy(f->unlink_path, host, n);
    }
    h = w32_handle_new(w, H_FILE);
    if (!h) { w32_file_release(f); w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return INVALID_HANDLE; }
    w32_handle_get(w, h, H_FILE)->u.file = f;
    w32_set_last_error(w, (exists && (disp == 2 || disp == 4)) ? W32_ERROR_ALREADY_EXISTS : 0);
    return h;
}

/* CreateFileA(name, access, share, security, disposition, flags, template) */
FN(k_CreateFileA) { const char *s; USE; r->u = INVALID_HANDLE; s = w32_str(w, a[0].p); if (s) r->u = create_file(w, s, a[1].u, a[4].u, a[5].u); }
FN(k_CreateFileW) { char buf[600]; USE; r->u = INVALID_HANDLE; if (w32_wstr(w, a[0].p, buf, sizeof buf)) r->u = create_file(w, buf, a[1].u, a[4].u, a[5].u); }

static int seek64(w32_file *f, int64_t off, uint32_t method, int64_t *out)
{
    int whence = method == 0 ? SEEK_SET : method == 1 ? SEEK_CUR : method == 2 ? SEEK_END : -1;
    if (!f->f || whence < 0) return 0;
#ifdef _WIN32
    if (_fseeki64(f->f, off, whence) != 0) return 0;
    *out = _ftelli64(f->f);
#else
    if (fseeko(f->f, (off_t)off, whence) != 0) return 0;
    *out = (int64_t)ftello(f->f);
#endif
    return *out >= 0;
}

/* ReadFile and WriteFile with an OVERLAPPED on a handle opened without
 * FILE_FLAG_OVERLAPPED: synchronous, at the offset it holds (Offset at 8,
 * OffsetHigh at 12) */
static int overlapped_seek(b32_win32 *w, w32_file *f, uint32_t ov)
{
    int64_t pos;
    uint64_t off = (uint64_t)w32_rd32(w, ov + 8) | (uint64_t)w32_rd32(w, ov + 12) << 32;
    if (f->std) return 1;
    f->last = 0;
    if (!seek64(f, (int64_t)off, 0, &pos)) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return 0; }
    return 1;
}

FN(k_ReadFile)
{
    w32_file *f;
    uint8_t *q;
    size_t n;
    USE;
    f = file_of(w, a[0].u);
    if (!f) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    q = w32_wr(w, a[1].p, a[2].u);
    if (!q) return;
    if (a[3].p) w32_wr32(w, a[3].p, 0);
    if (a[4].p && !overlapped_seek(w, f, a[4].p)) return;
    n = w32_file_read(f, q, a[2].u);
    if (a[3].p) w32_wr32(w, a[3].p, (uint32_t)n);
    /* a read at an OVERLAPPED offset past the end fails, as Windows' does */
    if (a[4].p && !n && a[2].u) { w32_set_last_error(w, W32_ERROR_HANDLE_EOF); return; }
    r->i = 1;
}

FN(k_WriteFile)
{
    w32_file *f;
    uint8_t *q;
    size_t n;
    USE;
    f = file_of(w, a[0].u);
    if (!f) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    q = w32_rd(w, a[1].p, a[2].u);
    if (!q) return;
    if (a[4].p && !overlapped_seek(w, f, a[4].p)) return;
    n = w32_file_write(w, f, q, a[2].u);
    if (a[3].p) w32_wr32(w, a[3].p, (uint32_t)n);
    r->i = n == a[2].u;
    if (!r->i) w32_set_last_error(w, W32_ERROR_ACCESS_DENIED);
}


/* SetFilePointer(h, low, *high, method) */
FN(k_SetFilePointer)
{
    w32_file *f;
    int64_t off, pos;
    USE;
    r->u = 0xFFFFFFFFu;
    f = file_of(w, a[0].u);
    if (!f) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    off = a[2].p ? (int64_t)((uint64_t)w32_rd32(w, a[2].p) << 32 | a[1].u) : (int64_t)a[1].i;
    if (!seek64(f, off, a[3].u, &pos)) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    if (a[2].p) w32_wr32(w, a[2].p, (uint32_t)((uint64_t)pos >> 32));
    w32_set_last_error(w, 0);
    r->u = (uint32_t)pos;
}

/* SetFilePointerEx(h, LARGE_INTEGER dist, *newpos, method) */
FN(k_SetFilePointerEx)
{
    w32_file *f;
    int64_t pos;
    USE;
    f = file_of(w, a[0].u);
    if (!f) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    if (!seek64(f, a[1].l, a[3].u, &pos)) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    if (a[2].p) put64(w, a[2].p, (uint64_t)pos);
    r->i = 1;
}

static int64_t file_size(w32_file *f)
{
    int64_t cur, end;
    if (!f->f) return -1;
#ifdef _WIN32
    cur = _ftelli64(f->f);
    _fseeki64(f->f, 0, SEEK_END);
    end = _ftelli64(f->f);
    _fseeki64(f->f, cur, SEEK_SET);
#else
    cur = (int64_t)ftello(f->f);
    fseeko(f->f, 0, SEEK_END);
    end = (int64_t)ftello(f->f);
    fseeko(f->f, (off_t)cur, SEEK_SET);
#endif
    return end;
}

FN(k_GetFileSize)
{
    w32_file *f;
    int64_t n;
    USE;
    f = file_of(w, a[0].u);
    n = f ? file_size(f) : -1;
    if (n < 0) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); r->u = 0xFFFFFFFFu; return; }
    if (a[1].p) w32_wr32(w, a[1].p, (uint32_t)((uint64_t)n >> 32));
    r->u = (uint32_t)n;
}
FN(k_GetFileSizeEx)
{
    w32_file *f;
    int64_t n;
    USE;
    f = file_of(w, a[0].u);
    n = f ? file_size(f) : -1;
    if (n < 0) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    put64(w, a[1].p, (uint64_t)n);
    r->i = 1;
}
FN(k_FlushFileBuffers) { w32_file *f; USE; f = file_of(w, a[0].u); if (f && f->f) fflush(f->f); r->i = f != NULL; }
FN(k_SetEndOfFile)
{
    w32_file *f;
    int64_t pos;
    USE;
    f = file_of(w, a[0].u);
    if (!f || !f->f) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    fflush(f->f);
    if (!seek64(f, 0, 1, &pos) || w32_ftruncate(f->f, pos) != 0) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return; }
    r->i = 1;
}

static int path_op(b32_win32 *w, uint32_t guest, char *host, size_t size, int write)
{
    const char *s = w32_str(w, guest);
    return s && w32_map_path(w, s, host, size, write);
}

FN(k_DeleteFileA)
{
    char host[1300];
    USE;
    if (!path_op(w, a[0].p, host, sizeof host, 1)) return;
    if (remove(host) != 0) { w32_set_last_error(w, errno == ENOENT ? W32_ERROR_FILE_NOT_FOUND : W32_ERROR_ACCESS_DENIED); return; }
    r->i = 1;
}
FN(k_DeleteFileW)
{
    char name[600], host[1300];
    USE;
    if (!w32_wstr(w, a[0].p, name, sizeof name) || !w32_map_path(w, name, host, sizeof host, 1)) return;
    if (remove(host) != 0) { w32_set_last_error(w, errno == ENOENT ? W32_ERROR_FILE_NOT_FOUND : W32_ERROR_ACCESS_DENIED); return; }
    r->i = 1;
}
FN(k_MoveFileA)
{
    char h1[1300], h2[1300];
    USE;
    if (!path_op(w, a[0].p, h1, sizeof h1, 1) || !path_op(w, a[1].p, h2, sizeof h2, 1)) return;
    if (host_exists(h2, NULL)) { w32_set_last_error(w, W32_ERROR_ALREADY_EXISTS); return; }
    if (rename(h1, h2) != 0) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return; }
    r->i = 1;
}
FN(k_CopyFileA)
{
    char h1[1300], h2[1300], buf[8192];
    FILE *in, *out;
    size_t n;
    USE;
    if (!path_op(w, a[0].p, h1, sizeof h1, 0) || !path_op(w, a[1].p, h2, sizeof h2, 1)) return;
    if (a[2].i && host_exists(h2, NULL)) { w32_set_last_error(w, W32_ERROR_FILE_EXISTS); return; }
    in = fopen(h1, "rb");
    if (!in) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return; }
    out = fopen(h2, "wb");
    if (!out) { fclose(in); w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return; }
    while ((n = fread(buf, 1, sizeof buf, in)) > 0) fwrite(buf, 1, n, out);
    fclose(in);
    r->i = fclose(out) == 0;
}
FN(k_CreateDirectoryA)
{
    char host[1300];
    USE;
    if (!path_op(w, a[0].p, host, sizeof host, 1)) return;
    if (w32_mkdir(host) != 0) { w32_set_last_error(w, errno == EEXIST ? W32_ERROR_ALREADY_EXISTS : W32_ERROR_PATH_NOT_FOUND); return; }
    r->i = 1;
}
FN(k_RemoveDirectoryA)
{
    char host[1300];
    USE;
    if (!path_op(w, a[0].p, host, sizeof host, 1)) return;
#ifdef _WIN32
    if (_rmdir(host) != 0) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return; }
#else
    if (rmdir(host) != 0) { w32_set_last_error(w, W32_ERROR_ACCESS_DENIED); return; }
#endif
    r->i = 1;
}

static uint32_t attributes(b32_win32 *w, const char *guest)
{
    char host[1300];
    int is_dir = 0;
    if (!w32_map_path(w, guest, host, sizeof host, 0)) return 0xFFFFFFFFu;
    if (!host_exists(host, &is_dir)) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return 0xFFFFFFFFu; }
    return is_dir ? 0x10u : 0x20u;    /* DIRECTORY or ARCHIVE */
}
FN(k_GetFileAttributesA) { const char *s; USE; r->u = 0xFFFFFFFFu; s = w32_str(w, a[0].p); if (s) r->u = attributes(w, s); }
FN(k_GetFileAttributesW) { char buf[600]; USE; r->u = 0xFFFFFFFFu; if (w32_wstr(w, a[0].p, buf, sizeof buf)) r->u = attributes(w, buf); }

/* GetFileAttributesEx(name, level, data): WIN32_FILE_ATTRIBUTE_DATA, 36
 * bytes: attributes, three FILETIMEs, size high and low */
static void attributes_ex(b32_win32 *w, const char *guest, uint32_t data, b32_val *r)
{
    char host[1300];
    struct stat st;
    uint8_t *q;
    uint64_t ft;
    uint32_t v;
    if (!w32_map_path(w, guest, host, sizeof host, 0)) return;
    if (stat(host, &st) != 0) { w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND); return; }
    q = w32_wr(w, data, 36);
    if (!q) return;
    v = W32_ISDIR(st.st_mode) ? 0x10u : 0x20u;
    memcpy(q, &v, 4);
    ft = ((uint64_t)st.st_mtime + 11644473600ull) * 10000000ull;   /* seconds since 1970 to 100 ns since 1601 */
    memcpy(q + 4, &ft, 8);
    memcpy(q + 12, &ft, 8);
    memcpy(q + 20, &ft, 8);
    v = W32_ISDIR(st.st_mode) ? 0 : (uint32_t)((uint64_t)st.st_size >> 32);
    memcpy(q + 28, &v, 4);
    v = W32_ISDIR(st.st_mode) ? 0 : (uint32_t)st.st_size;
    memcpy(q + 32, &v, 4);
    r->i = 1;
}
FN(k_GetFileAttributesExA) { const char *s; USE; s = w32_str(w, a[0].p); if (s) attributes_ex(w, s, a[2].p, r); }
FN(k_GetFileAttributesExW) { char buf[600]; USE; if (w32_wstr(w, a[0].p, buf, sizeof buf)) attributes_ex(w, buf, a[2].p, r); }

FN(k_GetCurrentDirectoryA)
{
    uint32_t len;
    uint8_t *q;
    USE;
    len = (uint32_t)strlen(w->guest_dir);
    if (a[0].u < len + 1) { r->u = len + 1; return; }
    q = w32_wr(w, a[1].p, len + 1);
    if (!q) return;
    memcpy(q, w->guest_dir, len + 1);
    r->u = len;
}
FN(k_SetCurrentDirectoryA)
{
    const char *s;
    char host[1300];
    USE;
    s = w32_str(w, a[0].p);
    if (!s) return;
    /* the current directory stays at guest_dir; accept it and "." */
    r->i = w32_map_path(w, s, host, sizeof host, 0) && !strcmp(host, w->root);
    if (!r->i) w32_set_last_error(w, W32_ERROR_ACCESS_DENIED);
}
static void full_path(b32_win32 *w, const char *s, char *full, size_t size)
{
    char *c;
    int n;
    /* a path too long for full is cut short; callers check the length they get */
    if ((isalpha((unsigned char)s[0]) && s[1] == ':') || s[0] == '\\') n = snprintf(full, size, "%s", s);
    else n = snprintf(full, size, "%s\\%s", w->guest_dir, s[0] == '.' && (s[1] == '\\' || s[1] == '/') ? s + 2 : s);
    if (n < 0) full[0] = 0;
    for (c = full; *c; c++) if (*c == '/') *c = '\\';
}
/* GetFullPathName(name, size, buffer, &file part) */
FN(k_GetFullPathNameA)
{
    const char *s;
    char full[800];
    uint32_t len;
    uint8_t *q;
    USE;
    s = w32_str(w, a[0].p);
    if (!s) return;
    full_path(w, s, full, sizeof full);
    len = (uint32_t)strlen(full);
    if (a[1].u < len + 1) { r->u = len + 1; return; }
    q = w32_wr(w, a[2].p, len + 1);
    if (!q) return;
    memcpy(q, full, len + 1);
    if (a[3].p) {
        char *b = strrchr(full, '\\');
        w32_wr32(w, a[3].p, a[2].p + (uint32_t)(b ? b + 1 - full : 0));
    }
    r->u = len;
}
FN(k_GetFullPathNameW)
{
    char name[600], full[800];
    uint32_t len;
    USE;
    if (!w32_wstr(w, a[0].p, name, sizeof name)) return;
    full_path(w, name, full, sizeof full);
    len = (uint32_t)strlen(full);
    if (a[1].u < len + 1) { r->u = len + 1; return; }
    if (!w32_put_wstr(w, a[2].p, len + 1, full)) return;
    if (a[3].p) {
        char *b = strrchr(full, '\\');
        w32_wr32(w, a[3].p, a[2].p + 2u * (uint32_t)(b ? b + 1 - full : 0));
    }
    r->u = len;
}
static void copy_out(b32_win32 *w, const char *s, uint32_t buf, uint32_t n, b32_val *r)
{
    uint32_t len = (uint32_t)strlen(s);
    uint8_t *q;
    if (n < len + 1) { r->u = len + 1; return; }
    q = w32_wr(w, buf, len + 1);
    if (!q) return;
    memcpy(q, s, len + 1);
    r->u = len;
}
FN(k_GetTempPathA) { char t[300]; USE; snprintf(t, sizeof t, "%s\\", w->guest_dir); copy_out(w, t, a[1].p, a[0].u, r); }
FN(k_GetWindowsDirectoryA) { USE; copy_out(w, "C:\\WINDOWS", a[0].p, a[1].u, r); }
FN(k_GetSystemDirectoryA) { USE; copy_out(w, "C:\\WINDOWS\\system32", a[0].p, a[1].u, r); }
FN(k_GetTempPathW)
{
    char t[300];
    uint32_t len;
    USE;
    snprintf(t, sizeof t, "%s\\", w->guest_dir);
    len = (uint32_t)strlen(t);
    if (a[0].u < len + 1) { r->u = len + 1; return; }
    if (w32_put_wstr(w, a[1].p, len + 1, t)) r->u = len;
}
FN(k_GetDriveTypeA) { USE; r->u = 3; }   /* DRIVE_FIXED */
/* One process owns the guest's files, so a byte-range lock always gets
 * the range: LockFile(Ex) and UnlockFile(Ex) succeed. */
FN(k_LockFile) { USE; r->i = file_of(w, a[0].u) != NULL; if (!r->i) w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); }
FN(k_AreFileApisANSI) { USE; r->i = 1; }

/* FormatMessage(flags, source, id, language, buffer, size, args): only
 * system messages, as "Error N" text (there is no message table). With
 * FORMAT_MESSAGE_ALLOCATE_BUFFER the buffer comes from LocalAlloc and its
 * address goes where `buffer` points. */
static void format_message(b32_win32 *w, const b32_val *a, b32_val *r, int wide)
{
    char text[64];
    uint32_t len, size, buf = a[4].p;
    if (!(a[0].u & 0x1000u)) {     /* not FORMAT_MESSAGE_FROM_SYSTEM */
        w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER);
        return;
    }
    snprintf(text, sizeof text, "Error %u.\r\n", (unsigned)a[2].u);
    len = (uint32_t)strlen(text);
    size = (len + 1) * (wide ? 2u : 1u);
    if (a[0].u & 0x100u) {         /* FORMAT_MESSAGE_ALLOCATE_BUFFER */
        uint32_t m = b32_heap_alloc(w->p, size, 0, 1);
        if (!m) { w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY); return; }
        w32_wr32(w, buf, m);
        buf = m;
    } else if (a[5].u < len + 1) {
        w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER);
        return;
    }
    if (wide) { if (!w32_put_wstr(w, buf, len + 1, text)) return; }
    else {
        uint8_t *q = w32_wr(w, buf, len + 1);
        if (!q) return;
        memcpy(q, text, len + 1);
    }
    r->u = len;
}
FN(k_FormatMessageA) { USE; format_message(w, a, r, 0); }
FN(k_FormatMessageW) { USE; format_message(w, a, r, 1); }

/* ---- directory listings ------------------------------------------------------------------------------- */

struct w32_find {
    char **names;
    int n, at;
    char dir[1300];
};

void w32_find_free(w32_find *f)
{
    int i;
    if (!f) return;
    for (i = 0; i < f->n; i++) free(f->names[i]);
    free(f->names);
    free(f);
}

static int wild_match(const char *pat, const char *s)
{
    if (!strcmp(pat, "*.*") || !strcmp(pat, "*")) return 1;
    for (; *pat; pat++, s++) {
        if (*pat == '*') {
            for (pat++;; s++) {
                if (wild_match(pat, s)) return 1;
                if (!*s) return 0;
            }
        }
        if (!*s) return !strcmp(pat, ".") || !strcmp(pat, "*");
        if (*pat != '?' && tolower((unsigned char)*pat) != tolower((unsigned char)*s)) return 0;
    }
    return !*s;
}

/* Lists the host directory that holds the guest pattern's last component. */
w32_find *w32_find_open(b32_win32 *w, const char *pattern);
w32_find *w32_find_open(b32_win32 *w, const char *pattern)
{
    char dir_guest[600], host[1300];
    const char *pat, *slash1 = strrchr(pattern, '\\'), *slash2 = strrchr(pattern, '/');
    const char *slash = slash1 > slash2 ? slash1 : slash2;
    w32_find *f;
    int cap = 0;
    if (slash) {
        size_t n = (size_t)(slash - pattern);
        if (n >= sizeof dir_guest) return NULL;
        memcpy(dir_guest, pattern, n);
        dir_guest[n] = 0;
        if (!n) snprintf(dir_guest, sizeof dir_guest, "\\");
        pat = slash + 1;
    } else {
        snprintf(dir_guest, sizeof dir_guest, ".");
        pat = pattern;
    }
    if (!w32_map_path(w, dir_guest, host, sizeof host, 0)) return NULL;
    f = (w32_find *)calloc(1, sizeof *f);
    if (!f) return NULL;
    snprintf(f->dir, sizeof f->dir, "%s", host);
#ifdef _WIN32
    {
        WIN32_FIND_DATAA fd;
        char spec[1310];
        HANDLE h;
        snprintf(spec, sizeof spec, "%s\\*", host);
        h = FindFirstFileA(spec, &fd);
        if (h != INVALID_HANDLE_VALUE) {
            do {
                const char *name = fd.cFileName;
#else
    {
        DIR *d = opendir(host);
        struct dirent *e;
        if (d) {
            while ((e = readdir(d)) != NULL) {
                const char *name = e->d_name;
#endif
                if (!wild_match(pat, name)) continue;
                if (f->n == cap) {
                    char **nn;
                    cap = cap ? cap * 2 : 16;
                    nn = (char **)realloc(f->names, (size_t)cap * sizeof *nn);
                    if (!nn) break;
                    f->names = nn;
                }
                f->names[f->n] = (char *)malloc(strlen(name) + 1);
                if (!f->names[f->n]) break;
                strcpy(f->names[f->n++], name);
#ifdef _WIN32
            } while (FindNextFileA(h, &fd));
            FindClose(h);
        }
    }
#else
            }
            closedir(d);
        }
    }
#endif
    if (!f->n) {
        w32_find_free(f);
        w32_set_last_error(w, W32_ERROR_FILE_NOT_FOUND);
        return NULL;
    }
    return f;
}

/* Next entry: name, attributes, size and write time (seconds since 1970). */
int w32_find_next(w32_find *f, const char **name, uint32_t *attr, uint64_t *size, int64_t *mtime);
int w32_find_next(w32_find *f, const char **name, uint32_t *attr, uint64_t *size, int64_t *mtime)
{
    char path[1600];
    struct stat st;
    if (f->at >= f->n) return 0;
    *name = f->names[f->at++];
    snprintf(path, sizeof path, "%s/%s", f->dir, *name);
    if (stat(path, &st) == 0) {
        *attr = W32_ISDIR(st.st_mode) ? 0x10u : 0x20u;
        *size = (uint64_t)st.st_size;
        *mtime = (int64_t)st.st_mtime;
    } else {
        *attr = 0x20u;
        *size = 0;
        *mtime = 0;
    }
    return 1;
}

static int fill_find_data(b32_win32 *w, w32_find *f, uint32_t at, int wide)
{
    const char *name;
    uint32_t attr;
    uint64_t size, ft;
    int64_t mtime;
    uint8_t *q;
    uint32_t total = wide ? 592u : 320u;
    if (!w32_find_next(f, &name, &attr, &size, &mtime)) return 0;
    q = w32_wr(w, at, total);
    if (!q) return 0;
    memset(q, 0, total);
    memcpy(q, &attr, 4);
    ft = (uint64_t)(mtime + 11644473600ll) * 10000000u;
    memcpy(q + 4, &ft, 8); memcpy(q + 12, &ft, 8); memcpy(q + 20, &ft, 8);
    {
        uint32_t hi = (uint32_t)(size >> 32), lo = (uint32_t)size;
        memcpy(q + 28, &hi, 4);
        memcpy(q + 32, &lo, 4);
    }
    if (wide) w32_put_wstr(w, at + 44, 260, name);
    else snprintf((char *)q + 44, 260, "%s", name);
    return 1;
}

static uint32_t find_first(b32_win32 *w, const char *pattern, uint32_t data, int wide)
{
    w32_find *f = w32_find_open(w, pattern);
    uint32_t h;
    if (!f) return INVALID_HANDLE;
    h = w32_handle_new(w, H_FIND);
    if (!h) { w32_find_free(f); w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return INVALID_HANDLE; }
    w32_handle_get(w, h, H_FIND)->u.find = f;
    if (!fill_find_data(w, f, data, wide)) { w32_handle_close(w, h); return INVALID_HANDLE; }
    return h;
}

FN(k_FindFirstFileA) { const char *s; USE; r->u = INVALID_HANDLE; s = w32_str(w, a[0].p); if (s) r->u = find_first(w, s, a[1].p, 0); }
FN(k_FindFirstFileW) { char b[600]; USE; r->u = INVALID_HANDLE; if (w32_wstr(w, a[0].p, b, sizeof b)) r->u = find_first(w, b, a[1].p, 1); }
/* FindFirstFileExW(name, level, data, search op, filter, flags) */
FN(k_FindFirstFileExW) { char b[600]; USE; r->u = INVALID_HANDLE; if (w32_wstr(w, a[0].p, b, sizeof b)) r->u = find_first(w, b, a[2].p, 1); }
FN(k_FindFirstFileExA) { const char *s; USE; r->u = INVALID_HANDLE; s = w32_str(w, a[0].p); if (s) r->u = find_first(w, s, a[2].p, 0); }

static void find_next(b32_win32 *w, uint32_t h, uint32_t data, int wide, b32_val *r)
{
    w32_handle *e = w32_handle_get(w, h, H_FIND);
    if (!e) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    r->i = fill_find_data(w, e->u.find, data, wide);
    if (!r->i) w32_set_last_error(w, W32_ERROR_NO_MORE_FILES);
}
FN(k_FindNextFileA) { USE; find_next(w, a[0].u, a[1].p, 0, r); }
FN(k_FindNextFileW) { USE; find_next(w, a[0].u, a[1].p, 1, r); }
FN(k_FindClose)
{
    USE;
    if (!w32_handle_get(w, a[0].u, H_FIND)) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    w32_handle_close(w, a[0].u);
    r->i = 1;
}

/* ---- code pages and strings ---------------------------------------------------------------------------- */

/* Code pages: everything is treated as Latin-1 except UTF-8 (65001). */
FN(k_GetACP) { USE; r->u = 1252; }
FN(k_GetOEMCP) { USE; r->u = 437; }
FN(k_IsValidCodePage) { USE; r->i = a[0].u == 1252 || a[0].u == 437 || a[0].u == 65001 || a[0].u == 0 || a[0].u == 1; }
FN(k_GetCPInfo)
{
    uint8_t *q;
    USE;
    q = w32_wr(w, a[1].p, 20);
    if (!q) return;
    memset(q, 0, 20);
    q[0] = a[0].u == 65001 ? 4 : 1;   /* MaxCharSize */
    q[4] = '?';                       /* DefaultChar */
    r->i = 1;
}

/* MultiByteToWideChar(cp, flags, src, srclen, dst, dstlen) */
FN(k_MultiByteToWideChar)
{
    long n;
    const uint8_t *s;
    uint32_t i, out = 0;
    uint16_t *tmp;
    USE;
    n = a[3].i < 0 ? w32_strlen(w, a[2].p, 0) : a[3].i;
    if (n < 0) return;
    if (a[3].i < 0) n++;              /* the terminator is converted too */
    s = w32_rd(w, a[2].p, (uint32_t)n);
    if (!s) return;
    tmp = (uint16_t *)malloc(((size_t)n + 1) * 2);
    if (!tmp) return;
    for (i = 0; i < (uint32_t)n;) {
        uint32_t ch = s[i++];
        if (a[0].u == 65001 && ch >= 0xC0) {
            int extra = ch >= 0xF0 ? 3 : ch >= 0xE0 ? 2 : 1;
            ch &= 0x3Fu >> extra;
            while (extra-- && i < (uint32_t)n && (s[i] & 0xC0) == 0x80) ch = ch << 6 | (s[i++] & 0x3Fu);
            if (ch > 0xFFFF) ch = 0xFFFD;
        }
        tmp[out++] = (uint16_t)ch;
    }
    if (!a[5].i) { r->i = (int32_t)out; free(tmp); return; }
    if (out > a[5].u) { w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); free(tmp); return; }
    {
        uint8_t *q = w32_wr(w, a[4].p, out * 2);
        if (q) { memcpy(q, tmp, out * 2); r->i = (int32_t)out; }
    }
    free(tmp);
}

/* WideCharToMultiByte(cp, flags, src, srclen, dst, dstlen, default, used) */
FN(k_WideCharToMultiByte)
{
    long n;
    const uint8_t *s;
    uint32_t i, out = 0;
    uint8_t *tmp;
    int used = 0;
    USE;
    n = a[3].i < 0 ? w32_strlen(w, a[2].p, 1) : a[3].i;
    if (n < 0) return;
    if (a[3].i < 0) n++;
    s = w32_rd(w, a[2].p, (uint32_t)n * 2);
    if (!s) return;
    tmp = (uint8_t *)malloc((size_t)n * 3 + 1);
    if (!tmp) return;
    for (i = 0; i < (uint32_t)n; i++) {
        uint32_t ch = s[2 * i] | (uint32_t)s[2 * i + 1] << 8;
        if (a[0].u == 65001) {
            if (ch < 0x80) tmp[out++] = (uint8_t)ch;
            else if (ch < 0x800) { tmp[out++] = (uint8_t)(0xC0 | ch >> 6); tmp[out++] = (uint8_t)(0x80 | (ch & 0x3F)); }
            else { tmp[out++] = (uint8_t)(0xE0 | ch >> 12); tmp[out++] = (uint8_t)(0x80 | (ch >> 6 & 0x3F)); tmp[out++] = (uint8_t)(0x80 | (ch & 0x3F)); }
        } else if (ch < 0x100) tmp[out++] = (uint8_t)ch;
        else { tmp[out++] = '?'; used = 1; }
    }
    if (a[7].p) w32_wr32(w, a[7].p, (uint32_t)used);
    if (!a[5].i) { r->i = (int32_t)out; free(tmp); return; }
    if (out > a[5].u) { w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); free(tmp); return; }
    {
        uint8_t *q = w32_wr(w, a[4].p, out);
        if (q) { memcpy(q, tmp, out); r->i = (int32_t)out; }
    }
    free(tmp);
}

/* CT_CTYPE1 bits for a Latin-1 character */
static uint16_t ctype1(unsigned ch)
{
    uint16_t t = 0;
    if (ch > 0xFF) return 0x100;          /* C1_ALPHA for anything beyond */
    if (isupper((int)ch) && ch < 0x80) t |= 0x001;
    if (islower((int)ch) && ch < 0x80) t |= 0x002;
    if (isdigit((int)ch) && ch < 0x80) t |= 0x004;
    if (ch == ' ' || (ch >= 9 && ch <= 13)) t |= 0x008;
    if (ch < 0x80 && ispunct((int)ch)) t |= 0x010;
    if (ch < 0x20 || ch == 0x7F) t |= 0x020;
    if (ch == ' ' || ch == '\t') t |= 0x040;
    if (ch < 0x80 && isxdigit((int)ch)) t |= 0x080;
    if (ch < 0x80 && isalpha((int)ch)) t |= 0x100;
    if (ch == 0x20 || ch == 0) t |= 0x200 & 0;   /* C1_DEFINED (0x200) is not set by old systems */
    return t;
}

/* GetStringTypeW(type, src, n, out) */
FN(k_GetStringTypeW)
{
    long n;
    const uint8_t *s;
    uint8_t *q;
    long i;
    USE;
    n = a[2].i < 0 ? w32_strlen(w, a[1].p, 1) + 1 : a[2].i;
    if (n <= 0 || a[0].u != 1) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    s = w32_rd(w, a[1].p, (uint32_t)n * 2);
    q = w32_wr(w, a[3].p, (uint32_t)n * 2);
    if (!s || !q) return;
    for (i = 0; i < n; i++) {
        uint16_t t = ctype1(s[2 * i] | (unsigned)s[2 * i + 1] << 8);
        memcpy(q + 2 * i, &t, 2);
    }
    r->i = 1;
}

/* GetStringTypeA(locale, type, src, n, out) */
FN(k_GetStringTypeA)
{
    long n, i;
    const uint8_t *s;
    uint8_t *q;
    USE;
    n = a[3].i < 0 ? w32_strlen(w, a[2].p, 0) + 1 : a[3].i;
    if (n <= 0 || a[1].u != 1) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    s = w32_rd(w, a[2].p, (uint32_t)n);
    q = w32_wr(w, a[4].p, (uint32_t)n * 2);
    if (!s || !q) return;
    for (i = 0; i < n; i++) {
        uint16_t t = ctype1(s[i]);
        memcpy(q + 2 * i, &t, 2);
    }
    r->i = 1;
}

/* LCMapStringA/W(locale, flags, src, n, dst, dstn) */
static void lcmap(b32_win32 *w, const b32_val *a, b32_val *r, int wide)
{
    unsigned cs = wide ? 2 : 1;
    long n = a[3].i < 0 ? w32_strlen(w, a[2].p, wide) + 1 : a[3].i, i;
    const uint8_t *s;
    uint8_t *q;
    if (n <= 0) return;
    if (!a[5].i) { r->i = (int32_t)n; return; }
    if (a[5].i < n) { w32_set_last_error(w, W32_ERROR_INSUFFICIENT_BUFFER); return; }
    s = w32_rd(w, a[2].p, (uint32_t)n * cs);
    q = w32_wr(w, a[4].p, (uint32_t)n * cs);
    if (!s || !q) return;
    for (i = 0; i < n; i++) {
        unsigned ch = s[i * cs] | (wide ? (unsigned)s[i * cs + 1] << 8 : 0);
        if (ch < 0x80) {
            if (a[1].u & 0x100) ch = (unsigned)tolower((int)ch);
            if (a[1].u & 0x200) ch = (unsigned)toupper((int)ch);
        }
        q[i * cs] = (uint8_t)ch;
        if (wide) q[i * cs + 1] = (uint8_t)(ch >> 8);
    }
    r->i = (int32_t)n;
}
FN(k_LCMapStringA) { USE; lcmap(w, a, r, 0); }
FN(k_LCMapStringW) { USE; lcmap(w, a, r, 1); }

/* CompareStringA/W(locale, flags, s1, n1, s2, n2) */
static void compare_string(b32_win32 *w, const b32_val *a, b32_val *r, int wide)
{
    unsigned cs = wide ? 2 : 1;
    long n1 = a[3].i < 0 ? w32_strlen(w, a[2].p, wide) : a[3].i;
    long n2 = a[5].i < 0 ? w32_strlen(w, a[4].p, wide) : a[5].i, i;
    const uint8_t *s1, *s2;
    if (n1 < 0 || n2 < 0) return;
    s1 = w32_rd(w, a[2].p, (uint32_t)n1 * cs);
    s2 = w32_rd(w, a[4].p, (uint32_t)n2 * cs);
    if (!s1 || !s2) return;
    for (i = 0; i < n1 && i < n2; i++) {
        unsigned c1 = s1[i * cs] | (wide ? (unsigned)s1[i * cs + 1] << 8 : 0);
        unsigned c2 = s2[i * cs] | (wide ? (unsigned)s2[i * cs + 1] << 8 : 0);
        if (a[1].u & 1) {     /* NORM_IGNORECASE */
            if (c1 < 0x80) c1 = (unsigned)tolower((int)c1);
            if (c2 < 0x80) c2 = (unsigned)tolower((int)c2);
        }
        if (c1 != c2) { r->i = c1 < c2 ? 1 : 3; return; }
    }
    r->i = n1 < n2 ? 1 : n1 > n2 ? 3 : 2;
}
FN(k_CompareStringA) { USE; compare_string(w, a, r, 0); }
FN(k_CompareStringW) { USE; compare_string(w, a, r, 1); }

/* GetLocaleInfoA(locale, type, buf, n): the few values the CRT asks for */
FN(k_GetLocaleInfoA)
{
    const char *v;
    char tmp[16];
    USE;
    switch (a[1].u & 0xFFFF) {
    case 0x1004: v = "1252"; break;       /* LOCALE_IDEFAULTANSICODEPAGE */
    case 0x000B: v = "437"; break;        /* LOCALE_IDEFAULTCODEPAGE */
    case 0x000E: v = "."; break;          /* LOCALE_SDECIMAL */
    case 0x000F: v = ","; break;          /* LOCALE_STHOUSAND */
    case 0x0001: v = "0409"; break;       /* LOCALE_ILANGUAGE */
    case 0x0003: v = "ENU"; break;        /* LOCALE_SABBREVLANGNAME */
    case 0x0007: v = "USA"; break;        /* LOCALE_SABBREVCTRYNAME */
    default: snprintf(tmp, sizeof tmp, "%s", ""); v = tmp; break;
    }
    if (!a[3].i) { r->i = (int32_t)strlen(v) + 1; return; }
    copy_out(w, v, a[2].p, a[3].u, r);
    if (r->i) r->i++;
}
FN(k_GetUserDefaultLCID) { USE; r->u = 0x409; }

FN(k_lstrlenA) { long n; USE; if (!a[0].p) return; n = w32_strlen(w, a[0].p, 0); r->i = n < 0 ? 0 : (int32_t)n; }
FN(k_lstrlenW) { long n; USE; if (!a[0].p) return; n = w32_strlen(w, a[0].p, 1); r->i = n < 0 ? 0 : (int32_t)n; }
FN(k_lstrcpyA)
{
    long n;
    uint8_t *q;
    USE;
    n = w32_strlen(w, a[1].p, 0);
    if (n < 0) return;
    q = w32_wr(w, a[0].p, (uint32_t)n + 1);
    if (!q) return;
    memmove(q, p->mem->base + a[1].p, (size_t)n + 1);
    r->u = a[0].p;
}
FN(k_lstrcpynA)
{
    long n;
    uint8_t *q;
    USE;
    if (a[2].i <= 0) { r->u = a[0].p; return; }
    n = w32_strlen(w, a[1].p, 0);
    if (n < 0) return;
    if (n > a[2].i - 1) n = a[2].i - 1;
    q = w32_wr(w, a[0].p, (uint32_t)n + 1);
    if (!q) return;
    memmove(q, p->mem->base + a[1].p, (size_t)n);
    q[n] = 0;
    r->u = a[0].p;
}
FN(k_lstrcatA)
{
    long n1, n2;
    uint8_t *q;
    USE;
    n1 = w32_strlen(w, a[0].p, 0);
    n2 = w32_strlen(w, a[1].p, 0);
    if (n1 < 0 || n2 < 0) return;
    q = w32_wr(w, a[0].p + (uint32_t)n1, (uint32_t)n2 + 1);
    if (!q) return;
    memmove(q, p->mem->base + a[1].p, (size_t)n2 + 1);
    r->u = a[0].p;
}
static int lstrcmp_(b32_win32 *w, uint32_t x, uint32_t y, int icase)
{
    const char *s1 = w32_str(w, x), *s2 = w32_str(w, y);
    if (!s1 || !s2) return 0;
    for (;; s1++, s2++) {
        int c1 = (unsigned char)*s1, c2 = (unsigned char)*s2;
        if (icase) { c1 = tolower(c1); c2 = tolower(c2); }
        if (c1 != c2) return c1 < c2 ? -1 : 1;
        if (!c1) return 0;
    }
}
FN(k_lstrcmpA) { USE; r->i = lstrcmp_(w, a[0].p, a[1].p, 0); }
FN(k_lstrcmpiA) { USE; r->i = lstrcmp_(w, a[0].p, a[1].p, 1); }

/* RtlZeroMemory / RtlMoveMemory / RtlFillMemory (stdcall in kernel32 and ntdll) */
FN(k_RtlZeroMemory) { uint8_t *q; USE; q = w32_wr(w, a[0].p, a[1].u); if (q) memset(q, 0, a[1].u); }
FN(k_RtlFillMemory) { uint8_t *q; USE; q = w32_wr(w, a[0].p, a[1].u); if (q) memset(q, a[2].i, a[1].u); }
FN(k_RtlMoveMemory)
{
    uint8_t *d, *s;
    USE;
    s = w32_rd(w, a[1].p, a[2].u);
    d = s ? w32_wr(w, a[0].p, a[2].u) : NULL;
    if (d) memmove(d, s, a[2].u);
}

/* ---- the table -------------------------------------------------------------------------------------------- */

#define S B32_STDCALL
static const w32_export kernel32[] = {
    { "GetLastError", "u()", S, k_GetLastError },
    { "SetLastError", "v(u)", S, k_SetLastError },
    { "SetErrorMode", "u(u)", S, k_SetErrorMode },
    { "GetCurrentProcess", "u()", S, k_GetCurrentProcess },
    { "GetCurrentProcessId", "u()", S, k_GetCurrentProcessId },
    { "GetCurrentThreadId", "u()", S, k_GetCurrentThreadId },
    { "ExitProcess", "v(u)", S, k_ExitProcess },
    { "TerminateProcess", "i(uu)", S, k_TerminateProcess },
    { "FatalAppExitA", "v(up)", S, k_FatalAppExitA },
    { "DebugBreak", "v()", S, k_DebugBreak },
    { "SetUnhandledExceptionFilter", "p(p)", S, k_SetUnhandledExceptionFilter },
    { "UnhandledExceptionFilter", "i(p)", S, k_UnhandledExceptionFilter },
    { "IsDebuggerPresent", "i()", S, k_IsDebuggerPresent },
    { "OutputDebugStringA", "v(p)", S, k_OutputDebugStringA },
    { "OutputDebugStringW", "v(p)", S, k_OutputDebugStringW },
    { "GetVersion", "u()", S, k_GetVersion },
    { "GetVersionExA", "i(p)", S, k_GetVersionExA },
    { "GetVersionExW", "i(p)", S, k_GetVersionExW },
    { "GetSystemInfo", "v(p)", S, k_GetSystemInfo },
    { "GetNativeSystemInfo", "v(p)", S, k_GetSystemInfo },
    { "IsProcessorFeaturePresent", "i(u)", S, k_IsProcessorFeaturePresent },
    { "GlobalMemoryStatus", "v(p)", S, k_GlobalMemoryStatus },
    { "GetComputerNameA", "i(pp)", S, k_GetComputerNameA },
    { "GetModuleHandleA", "u(p)", S, k_GetModuleHandleA },
    { "GetModuleHandleW", "u(p)", S, k_GetModuleHandleW },
    { "GetModuleHandleExA", "i(upp)", S, k_GetModuleHandleExA },
    { "GetModuleHandleExW", "i(upp)", S, k_GetModuleHandleExW },
    { "GetModuleFileNameA", "u(upu)", S, k_GetModuleFileNameA },
    { "GetModuleFileNameW", "u(upu)", S, k_GetModuleFileNameW },
    { "LoadLibraryA", "u(p)", S, k_LoadLibraryA },
    { "LoadLibraryW", "u(p)", S, k_LoadLibraryW },
    { "LoadLibraryExA", "u(puu)", S, k_LoadLibraryExA },
    { "LoadLibraryExW", "u(puu)", S, k_LoadLibraryExW },
    { "FreeLibrary", "i(u)", S, k_FreeLibrary },
    { "DisableThreadLibraryCalls", "i(u)", S, k_DisableThreadLibraryCalls },
    { "GetProcAddress", "p(up)", S, k_GetProcAddress },
    { "GetProcessHeap", "u()", S, k_GetProcessHeap },
    { "HeapCreate", "u(uuu)", S, k_HeapCreate },
    { "HeapDestroy", "i(u)", S, k_HeapDestroy },
    { "HeapAlloc", "p(uuu)", S, k_HeapAlloc },
    { "HeapReAlloc", "p(uupu)", S, k_HeapReAlloc },
    { "HeapFree", "i(uup)", S, k_HeapFree },
    { "HeapSize", "u(uup)", S, k_HeapSize },
    { "HeapValidate", "i(uup)", S, k_HeapValidate },
    { "HeapCompact", "u(uu)", S, k_HeapCompact },
    { "HeapLock", "i(u)", S, k_ReturnTrue },
    { "HeapUnlock", "i(u)", S, k_ReturnTrue },
    { "HeapSetInformation", "i(uupu)", S, k_ReturnTrue },
    { "GlobalAlloc", "p(uu)", S, k_GlobalAlloc },
    { "GlobalFree", "p(p)", S, k_GlobalFree },
    { "GlobalReAlloc", "p(puu)", S, k_GlobalReAlloc },
    { "GlobalSize", "u(p)", S, k_GlobalSize },
    { "GlobalLock", "p(p)", S, k_GlobalLock },
    { "GlobalUnlock", "i(p)", S, k_ReturnTrue },
    { "LocalAlloc", "p(uu)", S, k_GlobalAlloc },
    { "LocalFree", "p(p)", S, k_GlobalFree },
    { "LocalReAlloc", "p(puu)", S, k_GlobalReAlloc },
    { "LocalSize", "u(p)", S, k_GlobalSize },
    { "LocalLock", "p(p)", S, k_GlobalLock },
    { "LocalUnlock", "i(p)", S, k_ReturnTrue },
    { "VirtualAlloc", "p(puuu)", S, k_VirtualAlloc },
    { "VirtualFree", "i(puu)", S, k_VirtualFree },
    { "VirtualProtect", "i(puup)", S, k_VirtualProtect },
    { "VirtualQuery", "u(ppu)", S, k_VirtualQuery },
    { "IsBadReadPtr", "i(pu)", S, k_IsBadReadPtr },
    { "IsBadWritePtr", "i(pu)", S, k_IsBadWritePtr },
    { "IsBadCodePtr", "i(p)", S, k_IsBadCodePtr },
    { "IsBadStringPtrA", "i(pu)", S, k_IsBadStringPtrA },
    { "TlsAlloc", "u()", S, k_TlsAlloc },
    { "TlsFree", "i(u)", S, k_TlsFree },
    { "TlsGetValue", "u(u)", S, k_TlsGetValue },
    { "TlsSetValue", "i(uu)", S, k_TlsSetValue },
    { "FlsAlloc", "u(p)", S, k_TlsAlloc },
    { "FlsFree", "i(u)", S, k_TlsFree },
    { "FlsGetValue", "u(u)", S, k_TlsGetValue },
    { "FlsSetValue", "i(uu)", S, k_TlsSetValue },
    { "InterlockedIncrement", "i(p)", S, k_InterlockedIncrement },
    { "InterlockedDecrement", "i(p)", S, k_InterlockedDecrement },
    { "InterlockedExchange", "i(pi)", S, k_InterlockedExchange },
    { "InterlockedExchangeAdd", "i(pi)", S, k_InterlockedExchangeAdd },
    { "InterlockedCompareExchange", "i(pii)", S, k_InterlockedCompareExchange },
    { "InitializeSListHead", "v(p)", S, k_InitializeSListHead },
    { "InterlockedFlushSList", "p(p)", S, k_InterlockedFlushSList },
    { "InterlockedPushEntrySList", "p(pp)", S, k_InterlockedPushEntrySList },
    { "InterlockedPopEntrySList", "p(p)", S, k_InterlockedPopEntrySList },
    { "CloseHandle", "i(u)", S, k_CloseHandle },
    { "EncodePointer", "p(p)", S, k_EncodePointer },
    { "DecodePointer", "p(p)", S, k_EncodePointer },
    { "EncodeSystemPointer", "p(p)", S, k_EncodePointer },
    { "DecodeSystemPointer", "p(p)", S, k_EncodePointer },
    { "GetTickCount", "u()", S, k_GetTickCount },
    { "GetTickCount64", "l()", S, k_GetTickCount64 },
    { "QueryPerformanceCounter", "i(p)", S, k_QueryPerformanceCounter },
    { "QueryPerformanceFrequency", "i(p)", S, k_QueryPerformanceFrequency },
    { "GetSystemTimeAsFileTime", "v(p)", S, k_GetSystemTimeAsFileTime },
    { "GetSystemTimePreciseAsFileTime", "v(p)", S, k_GetSystemTimeAsFileTime },
    { "GetSystemTime", "v(p)", S, k_GetSystemTime },
    { "GetLocalTime", "v(p)", S, k_GetLocalTime },
    { "FileTimeToSystemTime", "i(pp)", S, k_FileTimeToSystemTime },
    { "SystemTimeToFileTime", "i(pp)", S, k_SystemTimeToFileTime },
    { "FileTimeToLocalFileTime", "i(pp)", S, k_FileTimeToLocalFileTime },
    { "LocalFileTimeToFileTime", "i(pp)", S, k_LocalFileTimeToFileTime },
    { "CompareFileTime", "i(pp)", S, k_CompareFileTime },
    { "GetTimeZoneInformation", "u(p)", S, k_GetTimeZoneInformation },
    { "GetCommandLineA", "p()", S, k_GetCommandLineA },
    { "GetCommandLineW", "p()", S, k_GetCommandLineW },
    { "GetEnvironmentStrings", "p()", S, k_GetEnvironmentStrings },
    { "GetEnvironmentStringsA", "p()", S, k_GetEnvironmentStrings },
    { "GetEnvironmentStringsW", "p()", S, k_GetEnvironmentStringsW },
    { "FreeEnvironmentStringsA", "i(p)", S, k_ReturnTrue },
    { "FreeEnvironmentStringsW", "i(p)", S, k_ReturnTrue },
    { "GetEnvironmentVariableA", "u(ppu)", S, k_GetEnvironmentVariableA },
    { "GetEnvironmentVariableW", "u(ppu)", S, k_GetEnvironmentVariableA },
    { "SetEnvironmentVariableA", "i(pp)", S, k_SetEnvironmentVariableA },
    { "SetEnvironmentVariableW", "i(pp)", S, k_SetEnvironmentVariableA },
    { "GetStartupInfoA", "v(p)", S, k_GetStartupInfoA },
    { "GetStartupInfoW", "v(p)", S, k_GetStartupInfoA },
    { "GetStdHandle", "u(u)", S, k_GetStdHandle },
    { "SetStdHandle", "i(uu)", S, k_ReturnTrue },
    { "GetFileType", "u(u)", S, k_GetFileType },
    { "SetHandleCount", "u(u)", S, k_SetHandleCount },
    { "GetConsoleMode", "i(up)", S, k_GetConsoleMode },
    { "GetConsoleCP", "u()", S, k_GetConsoleCP },
    { "GetConsoleOutputCP", "u()", S, k_GetConsoleCP },
    { "WriteConsoleA", "i(upupp)", S, k_WriteConsoleA },
    { "WriteConsoleW", "i(upupp)", S, k_WriteConsoleW },
    { "SetConsoleCtrlHandler", "i(pi)", S, k_ReturnTrue },
    { "CreateFileA", "u(puupuuu)", S, k_CreateFileA },
    { "CreateFileW", "u(puupuuu)", S, k_CreateFileW },
    { "ReadFile", "i(upupp)", S, k_ReadFile },
    { "WriteFile", "i(upupp)", S, k_WriteFile },
    { "SetFilePointer", "u(uipu)", S, k_SetFilePointer },
    { "SetFilePointerEx", "i(ulpu)", S, k_SetFilePointerEx },
    { "GetFileSize", "u(up)", S, k_GetFileSize },
    { "GetFileSizeEx", "i(up)", S, k_GetFileSizeEx },
    { "FlushFileBuffers", "i(u)", S, k_FlushFileBuffers },
    { "SetEndOfFile", "i(u)", S, k_SetEndOfFile },
    { "DeleteFileA", "i(p)", S, k_DeleteFileA },
    { "MoveFileA", "i(pp)", S, k_MoveFileA },
    { "CopyFileA", "i(ppi)", S, k_CopyFileA },
    { "CreateDirectoryA", "i(pp)", S, k_CreateDirectoryA },
    { "RemoveDirectoryA", "i(p)", S, k_RemoveDirectoryA },
    { "GetFileAttributesA", "u(p)", S, k_GetFileAttributesA },
    { "GetFileAttributesW", "u(p)", S, k_GetFileAttributesW },
    { "SetFileAttributesA", "i(pu)", S, k_ReturnTrue },
    { "GetCurrentDirectoryA", "u(up)", S, k_GetCurrentDirectoryA },
    { "SetCurrentDirectoryA", "i(p)", S, k_SetCurrentDirectoryA },
    { "GetFullPathNameA", "u(pupp)", S, k_GetFullPathNameA },
    { "GetTempPathA", "u(up)", S, k_GetTempPathA },
    { "GetWindowsDirectoryA", "u(pu)", S, k_GetWindowsDirectoryA },
    { "GetSystemDirectoryA", "u(pu)", S, k_GetSystemDirectoryA },
    { "GetFileAttributesExA", "i(pup)", S, k_GetFileAttributesExA },
    { "GetFileAttributesExW", "i(pup)", S, k_GetFileAttributesExW },
    { "GetFullPathNameW", "u(pupp)", S, k_GetFullPathNameW },
    { "GetTempPathW", "u(up)", S, k_GetTempPathW },
    { "GetDriveTypeW", "u(p)", S, k_GetDriveTypeA },
    { "DeleteFileW", "i(p)", S, k_DeleteFileW },
    { "LockFile", "i(uuuuu)", S, k_LockFile },
    { "UnlockFile", "i(uuuuu)", S, k_LockFile },
    { "LockFileEx", "i(uuuuup)", S, k_LockFile },
    { "UnlockFileEx", "i(uuuup)", S, k_LockFile },
    { "AreFileApisANSI", "i()", S, k_AreFileApisANSI },
    { "FormatMessageA", "u(upuupup)", S, k_FormatMessageA },
    { "FormatMessageW", "u(upuupup)", S, k_FormatMessageW },
    { "GetDriveTypeA", "u(p)", S, k_GetDriveTypeA },
    { "FindFirstFileA", "u(pp)", S, k_FindFirstFileA },
    { "FindFirstFileW", "u(pp)", S, k_FindFirstFileW },
    { "FindFirstFileExA", "u(pupupu)", S, k_FindFirstFileExA },
    { "FindFirstFileExW", "u(pupupu)", S, k_FindFirstFileExW },
    { "FindNextFileA", "i(up)", S, k_FindNextFileA },
    { "FindNextFileW", "i(up)", S, k_FindNextFileW },
    { "FindClose", "i(u)", S, k_FindClose },
    { "GetACP", "u()", S, k_GetACP },
    { "GetOEMCP", "u()", S, k_GetOEMCP },
    { "IsValidCodePage", "i(u)", S, k_IsValidCodePage },
    { "GetCPInfo", "i(up)", S, k_GetCPInfo },
    { "IsDBCSLeadByte", "i(u)", S, k_ReturnZero },
    { "IsDBCSLeadByteEx", "i(uu)", S, k_ReturnZero },
    { "MultiByteToWideChar", "i(uupipi)", S, k_MultiByteToWideChar },
    { "WideCharToMultiByte", "i(uupipipp)", S, k_WideCharToMultiByte },
    { "GetStringTypeA", "i(uupip)", S, k_GetStringTypeA },
    { "GetStringTypeW", "i(upip)", S, k_GetStringTypeW },
    { "LCMapStringA", "i(uupipi)", S, k_LCMapStringA },
    { "LCMapStringW", "i(uupipi)", S, k_LCMapStringW },
    { "CompareStringA", "i(uupipi)", S, k_CompareStringA },
    { "CompareStringW", "i(uupipi)", S, k_CompareStringW },
    { "GetLocaleInfoA", "i(uupi)", S, k_GetLocaleInfoA },
    { "GetUserDefaultLCID", "u()", S, k_GetUserDefaultLCID },
    { "GetSystemDefaultLCID", "u()", S, k_GetUserDefaultLCID },
    { "GetThreadLocale", "u()", S, k_GetUserDefaultLCID },
    { "IsValidLocale", "i(uu)", S, k_ReturnTrue },
    { "lstrlenA", "i(p)", S, k_lstrlenA },
    { "lstrlenW", "i(p)", S, k_lstrlenW },
    { "lstrcpyA", "p(pp)", S, k_lstrcpyA },
    { "lstrcpynA", "p(ppi)", S, k_lstrcpynA },
    { "lstrcatA", "p(pp)", S, k_lstrcatA },
    { "lstrcmpA", "i(pp)", S, k_lstrcmpA },
    { "lstrcmpiA", "i(pp)", S, k_lstrcmpiA },
    { "RtlZeroMemory", "v(pu)", S, k_RtlZeroMemory },
    { "RtlFillMemory", "v(pui)", S, k_RtlFillMemory },
    { "RtlMoveMemory", "v(ppu)", S, k_RtlMoveMemory },
};

static const w32_export ntdll[] = {
    { "RtlZeroMemory", "v(pu)", S, k_RtlZeroMemory },
    { "RtlFillMemory", "v(pui)", S, k_RtlFillMemory },
    { "RtlMoveMemory", "v(ppu)", S, k_RtlMoveMemory },
    { "RtlGetLastWin32Error", "u()", S, k_GetLastError },
};
#undef S

void w32_kernel32_init(b32_win32 *w)
{
    uint32_t i;
    w32_register(w, "kernel32", kernel32, sizeof kernel32 / sizeof kernel32[0]);
    w32_register(w, "ntdll", ntdll, sizeof ntdll / sizeof ntdll[0]);
    /* the process heap is heap 0, the one b32_process_malloc uses */
    w->process_heap = w32_handle_new(w, H_HEAP);
    w32_handle_get(w, w->process_heap, H_HEAP)->u.heap = 0;
    b32_mem_write(w->p->mem, B32_PEB_ADDR + 0x18, &w->process_heap, 4);    /* PEB.ProcessHeap */
    for (i = 0; i < 3; i++) w->std_files[i].std = (int)i + 1;
}
