/*
 * bridge32 Winsock add-on: wsock32.dll and ws2_32.dll for guest DLLs.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * An optional module, outside the bridge32 core and built only on its
 * public API. It provides the classic Winsock 1.1 calls (the BSD-style
 * socket functions, select, the name lookups, WSAStartup and friends)
 * under both DLL names, by name and by ordinal, as host functions that
 * run on the host's own sockets: Winsock on Windows, BSD sockets
 * elsewhere. Guest structs (sockaddr, fd_set, hostent, WSADATA, linger,
 * timeval) keep their 32-bit layouts and are converted on each call;
 * socket options and error codes are translated to Winsock's values.
 *
 * Nothing here is enabled by default: a guest DLL gets network access
 * only when its host calls b32_winsock_create. A host that would rather
 * route the guest's networking elsewhere can skip this module, or
 * override any single function after it with b32_process_add_import_sig.
 */
#ifndef BRIDGE32_WINSOCK_H
#define BRIDGE32_WINSOCK_H

#include "bridge32/bridge32.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(_WIN32) && defined(BRIDGE32_SHARED)
#  ifdef BRIDGE32_WINSOCK_BUILDING
#    define B32_WINSOCK_API __declspec(dllexport)
#  else
#    define B32_WINSOCK_API __declspec(dllimport)
#  endif
#elif defined(__GNUC__) && defined(BRIDGE32_SHARED)
#  define B32_WINSOCK_API __attribute__((visibility("default")))
#else
#  define B32_WINSOCK_API
#endif

typedef struct b32_winsock b32_winsock;

/* Registers the Winsock functions for wsock32 and ws2_32 in a process.
 * Call it after b32_process_add_win32 (if used) and before loading the
 * DLLs that import them; register host overrides after it. Returns NULL
 * when memory runs out or the host's own socket library fails to start.
 *
 * The functions keep their state (sockets, per-thread result buffers) in
 * the returned object, so it must outlive the process: call
 * b32_winsock_destroy after b32_process_destroy. */
B32_WINSOCK_API b32_winsock *b32_winsock_create(b32_process *p);

/* Closes every socket the guest left open and frees the state. Call it
 * after b32_process_destroy; it does not touch the process. */
B32_WINSOCK_API void b32_winsock_destroy(b32_winsock *ws);

#ifdef __cplusplus
}
#endif

#endif /* BRIDGE32_WINSOCK_H */
