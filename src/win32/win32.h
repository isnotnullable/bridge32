/*
 * Internal definitions for the built-in Windows imports (kernel32, msvcrt
 * and a few others): shared state, guest memory helpers that fault like
 * the real functions would, handles, files and paths.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_WIN32_H
#define B32_WIN32_H

/* POSIX calls (fseeko, localtime_r, clock_gettime, ...) on other hosts.
 * This header comes first in every file here. */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif

#include <sys/stat.h>
#ifdef _WIN32
#  define W32_ISDIR(m) (((m) & _S_IFMT) == _S_IFDIR)
#else
#  define W32_ISDIR(m) S_ISDIR(m)
#endif

#include "../loader/process.h"

#include <stdio.h>

#define W32_MAX_HANDLES 256
#define W32_MAX_FDS     256
#define W32_IOB_COUNT   20       /* msvcrt's static _iob array            */
#define W32_FILE_SIZE   32       /* sizeof(FILE) in 32-bit msvcrt         */
#define W32_TLS_SLOTS   64
#define W32_TEB_TLS     0xE10    /* TEB.TlsSlots                          */

/* Windows error codes the functions set. */
enum {
    W32_ERROR_SUCCESS = 0, W32_ERROR_INVALID_FUNCTION = 1, W32_ERROR_FILE_NOT_FOUND = 2,
    W32_ERROR_PATH_NOT_FOUND = 3, W32_ERROR_TOO_MANY_OPEN_FILES = 4, W32_ERROR_ACCESS_DENIED = 5,
    W32_ERROR_INVALID_HANDLE = 6, W32_ERROR_NOT_ENOUGH_MEMORY = 8, W32_ERROR_NO_MORE_FILES = 18,
    W32_ERROR_HANDLE_EOF = 38, W32_ERROR_NOT_SUPPORTED = 50, W32_ERROR_FILE_EXISTS = 80,
    W32_ERROR_INVALID_PARAMETER = 87, W32_ERROR_INSUFFICIENT_BUFFER = 122, W32_ERROR_MOD_NOT_FOUND = 126,
    W32_ERROR_PROC_NOT_FOUND = 127, W32_ERROR_ALREADY_EXISTS = 183, W32_ERROR_ENVVAR_NOT_FOUND = 203,
    W32_ERROR_NO_MORE_ITEMS = 259, W32_ERROR_INVALID_ADDRESS = 487
};

/* A host file behind a kernel32 handle, a CRT descriptor or a FILE. */
typedef struct w32_file {
    FILE *f;
    int   refs;
    int   std;          /* 0 for a real file; 1 stdin, 2 stdout, 3 stderr */
    int   append;
    int   last;         /* the last access, 1 read or 2 write: C needs a seek between the two */
    char *unlink_path;  /* FILE_FLAG_DELETE_ON_CLOSE: removed when the last reference goes */
} w32_file;

typedef enum { H_FREE = 0, H_FILE, H_FIND, H_HEAP, H_EVENT, H_MUTEX, H_MODULE, H_SEMAPHORE, H_THREAD,
               H_CUSTOM /* an add-on module's object (b32_win32_handle_new) */ } w32_htype;

typedef struct w32_find w32_find;

typedef struct {
    w32_htype type;
    union {
        w32_file *file; w32_find *find; unsigned heap;
        struct { int manual, set; } event;
        struct { b32_thread *owner; int count; } mutex;
        struct { int count, max; } sem;
        b32_thread *thread;
        struct { const b32_win32_handle_type *type; void *obj; } custom;
    } u;
} w32_handle;

/* A CRT descriptor (_open) or stream (fopen). */
typedef struct {
    w32_file *file;
    int text;           /* text mode: \n <-> \r\n                          */
    int eof, err;
    int ungot;          /* ungetc'd byte, or -1                            */
    int lastcr;         /* text-mode read: a \r is pending                 */
} w32_fd;

typedef struct w32_stream { uint32_t guest; int fd; struct w32_stream *next; } w32_stream;

typedef struct w32_fakemod { uint32_t base; char key[256]; struct w32_fakemod *next; } w32_fakemod;

/* A region made by VirtualAlloc, for MEM_RELEASE with size 0. */
typedef struct vregion { uint32_t base, size; struct vregion *next; } vregion;

typedef struct b32_win32 {
    b32_process *p;
    b32_win32_config cfg;
    char guest_dir[260];       /* the guest's current directory, no trailing \ */
    char root[1024];           /* host directory it maps to, "" for none     */

    w32_handle handles[W32_MAX_HANDLES];
    w32_fd fds[W32_MAX_FDS];
    w32_stream *streams;
    w32_file std_files[3];

    uint32_t iob;               /* guest _iob[20]                           */
    uint32_t data;              /* guest page with CRT data (ctype, ...)    */
    uint32_t pctype, ctype_tab, mb_cur_max, errno_addr, doserrno_addr;
    uint32_t cmdline_a, cmdline_w, env_a, env_w, argv, argc_addr, argv_addr, environ_addr;
    uint32_t pgmptr, acmdln, wcmdln, fmode, commode, osver_addr, winver_addr, winmajor_addr, winminor_addr;
    uint32_t huge_addr, adjust_fdiv, onexit_end;
    uint32_t ctime_buf, tm_buf, asctime_buf, tmpbuf;
    uint32_t onexit_table[64];
    int nonexit;

    uint32_t holdrand;
    uint32_t tls_used;         /* bitmap of TlsAlloc slots (64 bits in 2 words) */
    uint32_t tls_used_hi;
    int next_heap;
    uint64_t perf_base_us;
    int two_digit_exp;
    w32_fakemod *fakemods;
    uint32_t process_heap;      /* HANDLE of heap 0                          */
    uint32_t uef;               /* SetUnhandledExceptionFilter's filter      */
    uint32_t seh_dispatch_ret;  /* thunks a handler / the filter return to   */
    uint32_t seh_uef_ret;
    uint8_t *reserved;          /* reserved-not-committed pages, 1 bit each  */
    vregion *vregions;
} b32_win32;

/* ---- guest memory: checked access; a bad address ends the run with a page
 *      fault at that address, as the real function would crash. ---------- */

/* Host pointer for [a, a+n) when every page allows the access, else NULL
 * after recording the fault. n may be 0 (then a is not checked). */
uint8_t *w32_rd(b32_win32 *w, uint32_t a, uint32_t n);
uint8_t *w32_wr(b32_win32 *w, uint32_t a, uint32_t n);
/* Length of the guest string at a (bytes, or UTF-16 units when wide), or
 * -1 after recording the fault. */
long w32_strlen(b32_win32 *w, uint32_t a, int wide);
/* The guest string at a, NULL after a fault. */
const char *w32_str(b32_win32 *w, uint32_t a);
/* Copies a guest UTF-16 string into host text (characters above 0xFF
 * become '?'). Returns 0 after a fault. */
int w32_wstr(b32_win32 *w, uint32_t a, char *out, size_t size);
/* Writes host text as UTF-16 into a guest buffer of n units. */
int w32_put_wstr(b32_win32 *w, uint32_t a, uint32_t n, const char *s);
uint32_t w32_rd32(b32_win32 *w, uint32_t a);
void w32_wr32(b32_win32 *w, uint32_t a, uint32_t v);
/* Records a fault for a guest address without touching it. */
void w32_fault(b32_win32 *w, uint32_t a, int write);

void w32_set_last_error(b32_win32 *w, uint32_t e);
void w32_set_errno(b32_win32 *w, int e);
uint32_t w32_errno_addr(b32_win32 *w);

/* ---- registration ------------------------------------------------------- */

typedef struct {
    const char *name;
    const char *sig;
    b32_callconv cc;
    b32_bridge_fn fn;
} w32_export;

/* A cdecl function that reads its own arguments (x87 stack helpers, setjmp) */
typedef struct {
    const char *name;
    b32_hle_fn fn;
} w32_raw;

void w32_register(b32_win32 *w, const char *dll, const w32_export *t, size_t n);
void w32_register_raw(b32_win32 *w, const char *dll, const w32_raw *t, size_t n);
#if defined(__MINGW32__) && defined(__x86_64__)
/* msvcrt_math.c: 1 when the host function behind math function `name`
 * leaves the x87 alone (tried with the register stack full). */
int w32_math_keeps_x87(const char *name);
#endif
void w32_register_data(b32_win32 *w, const char *dll, const char *name, uint32_t addr);

/* ---- files ---------------------------------------------------------------- */

/* Maps a guest path to a host path under the root (read: 0, write: 1).
 * Returns 0 and sets the Windows error when it is outside or invalid. */
int w32_map_path(b32_win32 *w, const char *guest, char *host, size_t size, int write);
w32_file *w32_file_open(b32_win32 *w, const char *host_path, const char *mode);
void w32_file_release(w32_file *f);
size_t w32_file_write(b32_win32 *w, w32_file *f, const void *buf, size_t n);
size_t w32_file_read(w32_file *f, void *buf, size_t n);

/* Handles (kernel32). */
uint32_t w32_handle_new(b32_win32 *w, w32_htype t);
w32_handle *w32_handle_get(b32_win32 *w, uint32_t h, w32_htype t);
void w32_handle_close(b32_win32 *w, uint32_t h);

/* Modules for GetModuleHandle/GetProcAddress: a guest module's base, or a
 * small fake image for a built-in DLL. 0 when neither. */
uint32_t w32_module_handle(b32_win32 *w, const char *name);
uint32_t w32_proc_address(b32_win32 *w, uint32_t module, const char *name, uint16_t ordinal);

/* Time: microseconds since 1970 (the host clock or cfg.now). */
uint64_t w32_now_us(b32_win32 *w);

void w32_kernel32_init(b32_win32 *w);
void w32_msvcrt_init(b32_win32 *w);
void w32_misc_init(b32_win32 *w);
void w32_seh_init(b32_win32 *w);
void w32_thread_init(b32_win32 *w);
void w32_stdio_destroy(b32_win32 *w);

#endif
