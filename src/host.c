/*
 * The host's threads and locks (host.h): Win32 or pthreads.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#if defined(_WIN32)
#  define _CRT_RAND_S             /* rand_s, for b32_hrandom */
#endif
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L
#endif
#include "host.h"

#include <stdlib.h>
#include <string.h>

typedef struct { void (*fn)(void *); void *arg; } start_info;

#if defined(_WIN32)

#ifndef _WIN32_WINNT
#  define _WIN32_WINNT 0x0600     /* SRW locks and condition variables: Vista */
#endif
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#ifndef STACK_SIZE_PARAM_IS_A_RESERVATION
#  define STACK_SIZE_PARAM_IS_A_RESERVATION 0x00010000
#endif

void b32_hlock_init(b32_hlock *l) { InitializeSRWLock((PSRWLOCK)l); }
void b32_hlock_destroy(b32_hlock *l) { (void)l; }
void b32_hlock_lock(b32_hlock *l) { AcquireSRWLockExclusive((PSRWLOCK)l); }
void b32_hlock_unlock(b32_hlock *l) { ReleaseSRWLockExclusive((PSRWLOCK)l); }

void b32_hcond_init(b32_hcond *c) { InitializeConditionVariable((PCONDITION_VARIABLE)c); }
void b32_hcond_destroy(b32_hcond *c) { (void)c; }
void b32_hcond_wake_all(b32_hcond *c) { WakeAllConditionVariable((PCONDITION_VARIABLE)c); }

int b32_hcond_wait(b32_hcond *c, b32_hlock *l, uint64_t us)
{
    DWORD ms = INFINITE;
    if (us != B32_FOREVER) {
        uint64_t m = (us + 999) / 1000;
        ms = m > 0x7FFFFFFFu ? 0x7FFFFFFFu : (DWORD)m;
    }
    return SleepConditionVariableSRW((PCONDITION_VARIABLE)c, (PSRWLOCK)l, ms, 0) != 0;
}

static DWORD WINAPI start_thunk(LPVOID v)
{
    start_info s = *(start_info *)v;
    free(v);
    s.fn(s.arg);
    return 0;
}

int b32_hthread_start(void (*fn)(void *), void *arg, size_t stack_size)
{
    start_info *s = (start_info *)malloc(sizeof *s);
    HANDLE h;
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
    h = CreateThread(NULL, stack_size, start_thunk, s, stack_size ? STACK_SIZE_PARAM_IS_A_RESERVATION : 0, NULL);
    if (!h) { free(s); return 0; }
    CloseHandle(h);
    return 1;
}

void b32_hsleep(uint64_t us)
{
    if (us == 0) SwitchToThread();
    else Sleep((DWORD)((us + 999) / 1000));
}

uint64_t b32_hclock_us(void)
{
    LARGE_INTEGER f, n;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&n);
    return (uint64_t)(n.QuadPart / f.QuadPart) * 1000000u +
           (uint64_t)(n.QuadPart % f.QuadPart) * 1000000u / (uint64_t)f.QuadPart;
}

void b32_hrandom(void *buf, size_t n)
{
    uint8_t *b = (uint8_t *)buf;
    while (n) {
        unsigned v = 0;
        size_t k = n < sizeof v ? n : sizeof v;
        if (rand_s(&v) != 0) v = (unsigned)b32_hclock_us() * 2654435761u;
        memcpy(b, &v, k);
        b += k;
        n -= k;
    }
}

#else

#include <errno.h>
#include <sched.h>
#include <stdio.h>
#include <time.h>

void b32_hlock_init(b32_hlock *l) { pthread_mutex_init(&l->m, NULL); }
void b32_hlock_destroy(b32_hlock *l) { pthread_mutex_destroy(&l->m); }
void b32_hlock_lock(b32_hlock *l) { pthread_mutex_lock(&l->m); }
void b32_hlock_unlock(b32_hlock *l) { pthread_mutex_unlock(&l->m); }

void b32_hcond_init(b32_hcond *c) { pthread_cond_init(&c->c, NULL); }
void b32_hcond_destroy(b32_hcond *c) { pthread_cond_destroy(&c->c); }
void b32_hcond_wake_all(b32_hcond *c) { pthread_cond_broadcast(&c->c); }

int b32_hcond_wait(b32_hcond *c, b32_hlock *l, uint64_t us)
{
    struct timespec ts;
    if (us == B32_FOREVER) return pthread_cond_wait(&c->c, &l->m) == 0;
    /* the default clock of a condition variable is the wall clock; a jump
     * of it only makes one wait early or late, and every caller waits
     * again until its own deadline */
    clock_gettime(CLOCK_REALTIME, &ts);
    if (us > 86400ull * 1000000u) us = 86400ull * 1000000u;
    ts.tv_sec += (time_t)(us / 1000000u);
    ts.tv_nsec += (long)(us % 1000000u) * 1000;
    if (ts.tv_nsec >= 1000000000L) { ts.tv_nsec -= 1000000000L; ts.tv_sec++; }
    return pthread_cond_timedwait(&c->c, &l->m, &ts) != ETIMEDOUT;
}

static void *start_thunk(void *v)
{
    start_info s = *(start_info *)v;
    free(v);
    s.fn(s.arg);
    return NULL;
}

int b32_hthread_start(void (*fn)(void *), void *arg, size_t stack_size)
{
    start_info *s = (start_info *)malloc(sizeof *s);
    pthread_attr_t at;
    pthread_t th;
    int ok;
    if (!s) return 0;
    s->fn = fn;
    s->arg = arg;
    pthread_attr_init(&at);
    pthread_attr_setdetachstate(&at, PTHREAD_CREATE_DETACHED);
    if (stack_size) pthread_attr_setstacksize(&at, stack_size);
    ok = pthread_create(&th, &at, start_thunk, s) == 0;
    pthread_attr_destroy(&at);
    if (!ok) free(s);
    return ok;
}

void b32_hsleep(uint64_t us)
{
    struct timespec ts;
    if (us == 0) { sched_yield(); return; }
    ts.tv_sec = (time_t)(us / 1000000u);
    ts.tv_nsec = (long)(us % 1000000u) * 1000;
    while (nanosleep(&ts, &ts) != 0 && errno == EINTR) { }
}

uint64_t b32_hclock_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

void b32_hrandom(void *buf, size_t n)
{
    FILE *f = fopen("/dev/urandom", "rb");
    size_t got = f ? fread(buf, 1, n, f) : 0;
    if (f) fclose(f);
    if (got < n) {
        /* no /dev/urandom: the clock, stirred; not for real secrets */
        uint64_t x = b32_hclock_us() ^ (uint64_t)(uintptr_t)buf;
        uint8_t *b = (uint8_t *)buf;
        for (; got < n; got++) {
            x ^= x << 13; x ^= x >> 7; x ^= x << 17;
            b[got] = (uint8_t)(x >> 24);
        }
    }
}

#endif
