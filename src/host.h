/*
 * The host's threads, locks and thread-local storage, as far as the
 * process layer needs them (loader/thread.c).
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#ifndef B32_HOST_H
#define B32_HOST_H

#include <stddef.h>
#include <stdint.h>

#if defined(_WIN32)
/* an SRWLOCK and a CONDITION_VARIABLE are one pointer each, zero when new */
typedef struct { void *v; } b32_hlock;
typedef struct { void *v; } b32_hcond;
#  define B32_HLOCK_INIT { 0 }
#else
#  include <pthread.h>
typedef struct { pthread_mutex_t m; } b32_hlock;
typedef struct { pthread_cond_t c; } b32_hcond;
#  define B32_HLOCK_INIT { PTHREAD_MUTEX_INITIALIZER }
#endif

#if defined(_MSC_VER)
#  define B32_THREAD_LOCAL __declspec(thread)
#else
#  define B32_THREAD_LOCAL __thread
#endif

#define B32_FOREVER (~(uint64_t)0)

void b32_hlock_init(b32_hlock *l);
void b32_hlock_destroy(b32_hlock *l);
void b32_hlock_lock(b32_hlock *l);
void b32_hlock_unlock(b32_hlock *l);

void b32_hcond_init(b32_hcond *c);
void b32_hcond_destroy(b32_hcond *c);
void b32_hcond_wake_all(b32_hcond *c);
/* Waits with l held, for at most us microseconds (B32_FOREVER: no limit).
 * Returns 0 when the time ran out. May also return early for no reason. */
int  b32_hcond_wait(b32_hcond *c, b32_hlock *l, uint64_t us);

/* Starts a detached thread that runs fn(arg). 0 on failure. */
int  b32_hthread_start(void (*fn)(void *), void *arg, size_t stack_size);
void b32_hsleep(uint64_t us);
/* A monotonic clock in microseconds. */
uint64_t b32_hclock_us(void);
/* n random bytes from the host's generator, for the guest's CryptGenRandom
 * and BCryptGenRandom. */
void b32_hrandom(void *buf, size_t n);

#endif
