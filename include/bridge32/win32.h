/*
 * bridge32: the built-in Windows layer (kernel32, msvcrt and friends), and
 * the calls add-on modules use to share its kernel objects.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * bridge32.h includes this header, so embedders need only that one.
 */
#ifndef BRIDGE32_WIN32_H
#define BRIDGE32_WIN32_H

#include "bridge32.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ------------------------------------------------------------------------ */
/* Built-in Windows imports: kernel32, msvcrt and friends                   */
/* ------------------------------------------------------------------------ */

/* Settings for b32_process_add_win32. Zero-filled is a valid config with no
 * file access. */
typedef struct b32_win32_config {
    /* Host directory the guest's files live in. Guest paths are confined to
     * it: relative paths, and absolute ones under guest_dir, map inside it
     * (matching names without regard to case on case-sensitive hosts);
     * anything else fails with ERROR_ACCESS_DENIED. NULL: no file access. */
    const char *root;
    /* The guest-visible path of root, which is also the guest's current
     * directory and where its modules appear to be loaded from (for
     * GetModuleFileNameA). NULL means "C:\bridge32". */
    const char *guest_dir;
    int read_only;              /* refuse every write, create and delete */
    /* When set, writes, creates, renames and deletes are allowed only in
     * this directory under root and below it: a path relative to root, such
     * as "mymod". Reads still reach all of root. NULL: anywhere in root. A
     * write_dir that leaves root refuses every write. */
    const char *write_dir;
    /* Nonzero: refuse writes, creates, renames and deletes of program
     * files (.exe, .dll, .so, .dylib, .com, .bat, .cmd, .scr, .cpl, .sys,
     * .msi, .ps1, .vbs, .js, .lnk), so a guest can't plant or replace code
     * the host or the user might run. */
    int protect_programs;
    /* GetCommandLineA and the CRT's argv. NULL means "bridge32.exe". */
    const char *command_line;
    /* Text the guest writes to stdout (stream 1) or stderr (2), and
     * OutputDebugStringA (0), with \r\n line ends turned into \n. NULL:
     * stdout and stderr go to the host's, debug output to the process log. */
    void (*output)(void *user, int stream, const char *text, size_t len);
    /* Clocks, for reproducible runs. now_us: wall clock in microseconds
     * since 1970 (time, GetSystemTimeAsFileTime, ...). ticks_us: a
     * monotonic clock in microseconds (GetTickCount, QueryPerformanceCounter,
     * clock, timeGetTime). NULL uses the host's. */
    uint64_t (*now_us)(void *user);
    uint64_t (*ticks_us)(void *user);
    void *user;
    uint32_t reserved[8];       /* zero; room for later settings */
} b32_win32_config;

/* Registers built-in implementations of the kernel32 and C runtime
 * functions that DLLs of the msvcrt.dll era import: kernel32, msvcrt (also
 * answering to msvcrtd, msvcr70 and msvcr71), ntdll, user32 and winmm
 * basics. Memory comes from the guest heap; files from cfg->root. Imports
 * it does not know still become stubs that name themselves when called.
 * Register host overrides after this call. cfg may be NULL. */
B32_API b32_status b32_process_add_win32(b32_process *p, const b32_win32_config *cfg);


/* ------------------------------------------------------------------------ */
/* Kernel handles, for add-on modules                                       */
/* ------------------------------------------------------------------------ */

/* A module (Winsock, say) can put its own objects in the Windows layer's
 * handle table, so their values never collide with kernel32's handles and
 * CloseHandle and process teardown treat
 * them like any other. These need b32_process_add_win32 first; without it
 * they fail (0, NULL or B32_ERR_UNSUPPORTED). Call them from host functions
 * the guest called, or while no guest thread can run (see Threads).
 *
 * A kind of object: one static instance per kind, compared by address. */
typedef struct b32_win32_handle_type {
    const char *name;   /* for log messages */
    /* Called when the handle is closed (CloseHandle,
     * b32_win32_handle_close, or the end of the process). May be NULL. */
    void (*close)(b32_process *p, void *obj);
} b32_win32_handle_type;

/* A new handle for obj. Returns 0 when the table is full. A wait on it
 * (WaitForSingleObject) returns at once, as for a file. */
B32_API uint32_t b32_win32_handle_new(b32_process *p, const b32_win32_handle_type *type, void *obj);
/* The object behind h when it is a handle of that type, else NULL. */
B32_API void *b32_win32_handle_get(b32_process *p, uint32_t h, const b32_win32_handle_type *type);
/* Closes any handle, as CloseHandle does. B32_ERR_NOTFOUND when h is not
 * an open handle. */
B32_API b32_status b32_win32_handle_close(b32_process *p, uint32_t h);

/* Events the guest can wait on with WaitForSingleObject and
 * WaitForMultipleObjects, as CreateEvent makes (WSACreateEvent is one).
 * Setting one wakes the guest threads waiting for it. */
B32_API uint32_t   b32_win32_event_new(b32_process *p, int manual_reset, int initially_set);
B32_API b32_status b32_win32_event_set(b32_process *p, uint32_t h);
B32_API b32_status b32_win32_event_reset(b32_process *p, uint32_t h);

#ifdef __cplusplus
}
#endif

#endif /* BRIDGE32_WIN32_H */
