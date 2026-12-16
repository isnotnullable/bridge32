/*
 * Test DLL for guest threads. Built without a C runtime, like testdll: it
 * imports only kernel32, and has a hand-written TLS directory and a
 * DllMain that counts the threads it is told about.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "testdll.h"

typedef void *HANDLE;
typedef unsigned long DWORD;
typedef DWORD (__stdcall *thread_fn)(void *);
typedef struct { void *debug; long lock_count, recursion; HANDLE owner, sem; DWORD spin; } CRITICAL_SECTION;

#define K T_IMPORT
K HANDLE __stdcall CreateThread(void *sec, DWORD stack, thread_fn start, void *arg, DWORD flags, DWORD *id);
K void __stdcall ExitThread(DWORD code);
K int __stdcall GetExitCodeThread(HANDLE h, DWORD *code);
K DWORD __stdcall ResumeThread(HANDLE h);
K DWORD __stdcall GetCurrentThreadId(void);
K int __stdcall CloseHandle(HANDLE h);
K void __stdcall Sleep(DWORD ms);
K DWORD __stdcall WaitForSingleObject(HANDLE h, DWORD ms);
K DWORD __stdcall WaitForMultipleObjects(DWORD n, const HANDLE *h, int all, DWORD ms);
K HANDLE __stdcall CreateEventA(void *sec, int manual, int initial, const char *name);
K int __stdcall SetEvent(HANDLE h);
K HANDLE __stdcall CreateMutexA(void *sec, int owned, const char *name);
K int __stdcall ReleaseMutex(HANDLE h);
K HANDLE __stdcall CreateSemaphoreA(void *sec, long initial, long max, const char *name);
K int __stdcall ReleaseSemaphore(HANDLE h, long n, long *prev);
K void __stdcall InitializeCriticalSection(CRITICAL_SECTION *cs);
K void __stdcall EnterCriticalSection(CRITICAL_SECTION *cs);
K int __stdcall TryEnterCriticalSection(CRITICAL_SECTION *cs);
K void __stdcall LeaveCriticalSection(CRITICAL_SECTION *cs);
K void __stdcall DeleteCriticalSection(CRITICAL_SECTION *cs);
K DWORD __stdcall TlsAlloc(void);
K void *__stdcall TlsGetValue(DWORD slot);
K int __stdcall TlsSetValue(DWORD slot, void *v);
K DWORD __stdcall GetLastError(void);
K void __stdcall SetLastError(DWORD e);

#define INFINITE 0xFFFFFFFFu
#define WAIT_TIMEOUT 258u
#define STILL_ACTIVE 259u
#define MAXT 16

/* ---- TLS directory, as in testdll.c --------------------------------------- */

T_SECTION(".tls$AAA") char _tls_start = 0;
T_SECTION(".tls$BBB") int tls_value = 1234;
T_SECTION(".tls$ZZZ") char _tls_end = 0;
unsigned long _tls_index = 0;

static int *tls_slot(void)
{
    char **array = (char **)(uintptr_t)t_read_fs(0x2C);
    return (int *)(array[_tls_index] + ((char *)&tls_value - &_tls_start));
}

volatile int th_tls_attach = 0, th_tls_detach = 0;

static void __stdcall tls_callback(void *module, unsigned long reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 2) th_tls_attach++;
    if (reason == 3) th_tls_detach++;
}

typedef void (__stdcall *tls_cb)(void *, unsigned long, void *);
static tls_cb tls_callback_list[2] = { tls_callback, 0 };

T_TLS_DIR_SECTION const struct {
    void *start, *end, *index, *callbacks;
    unsigned long zero_fill, characteristics;
} _tls_used = { &_tls_start, &_tls_end, &_tls_index, tls_callback_list, 0, 0 };

/* ---- DllMain --------------------------------------------------------------- */

volatile int th_attach = 0, th_detach = 0;
static CRITICAL_SECTION work_cs;
static volatile int work_shared;

int __stdcall DllMain(void *module, unsigned long reason, void *reserved)
{
    (void)module; (void)reserved;
    if (reason == 1) InitializeCriticalSection(&work_cs);
    if (reason == 2) th_attach++;
    if (reason == 3) th_detach++;
    return 1;
}

/* ---- helpers --------------------------------------------------------------- */

static int join_all(HANDLE *h, int n)
{
    DWORD code;
    int i, sum = 0;
    if (WaitForMultipleObjects((DWORD)n, h, 1, INFINITE) != 0) return -1000000;
    for (i = 0; i < n; i++) {
        if (!GetExitCodeThread(h[i], &code)) return -2000000;
        sum += (int)code;
        CloseHandle(h[i]);
    }
    return sum;
}

/* ---- a critical section that matters ------------------------------------------ */

static CRITICAL_SECTION cs;
static volatile int shared;
static int cs_iters, cs_locked;

static DWORD __stdcall cs_proc(void *arg)
{
    int i;
    (void)arg;
    for (i = 0; i < cs_iters; i++) {
        int v;
        if (cs_locked) { EnterCriticalSection(&cs); EnterCriticalSection(&cs); }
        v = shared;
        Sleep(0);               /* another thread runs here */
        shared = v + 1;
        if (cs_locked) { LeaveCriticalSection(&cs); LeaveCriticalSection(&cs); }
    }
    return 1;
}

/* n threads add iters each to a counter, giving up their turn between the
 * read and the write. With the critical section the sum is exact. */
int __cdecl th_counter(int n, int iters, int locked)
{
    HANDLE h[MAXT];
    int i;
    if (n > MAXT) n = MAXT;
    shared = 0;
    cs_iters = iters;
    cs_locked = locked;
    InitializeCriticalSection(&cs);
    for (i = 0; i < n; i++) h[i] = CreateThread(0, 0, cs_proc, 0, 0, 0);
    if (join_all(h, n) != n) return -1;
    DeleteCriticalSection(&cs);
    return shared;
}

/* ---- time slices --------------------------------------------------------------- */

static volatile int spin_flag;
static volatile unsigned spin_count;

static DWORD __stdcall spin_proc(void *arg)
{
    (void)arg;
    while (spin_count < 1000) { }       /* the creator has to get turns too */
    spin_flag = 1;
    return 7;
}

/* Two threads that only spin, each waiting for the other. */
int __cdecl th_spin(void)
{
    HANDLE h;
    spin_flag = 0;
    spin_count = 0;
    h = CreateThread(0, 0, spin_proc, 0, 0, 0);
    while (!spin_flag) spin_count++;
    return join_all(&h, 1);
}

/* ---- TLS ------------------------------------------------------------------------- */

static HANDLE tls_go;
static DWORD tls_index2;

static DWORD __stdcall tls_proc(void *arg)
{
    int me = (int)(uintptr_t)arg, ok = 1;
    if (*tls_slot() != 1234) ok = 0;            /* a fresh copy of the template */
    if (TlsGetValue(tls_index2) != 0) ok = 0;   /* an empty slot */
    *tls_slot() = 5000 + me;
    TlsSetValue(tls_index2, (void *)(uintptr_t)(7000 + me));
    SetLastError(9000u + (DWORD)me);
    WaitForSingleObject(tls_go, INFINITE);      /* until every thread has written */
    if (*tls_slot() != 5000 + me) ok = 0;
    if ((int)(uintptr_t)TlsGetValue(tls_index2) != 7000 + me) ok = 0;
    SetLastError(9000u + (DWORD)me);            /* TlsGetValue cleared it */
    Sleep(1);
    if (GetLastError() != 9000u + (DWORD)me) ok = 0;
    return (DWORD)ok;
}

/* The number of threads whose static TLS, TlsAlloc slot and last error
 * stayed their own; negative when the caller's did not. */
int __cdecl th_tls(int n)
{
    HANDLE h[MAXT];
    int i, sum;
    if (n > MAXT) n = MAXT;
    tls_index2 = TlsAlloc();
    tls_go = CreateEventA(0, 1, 0, 0);          /* manual reset: wakes them all */
    *tls_slot() = 42;
    TlsSetValue(tls_index2, (void *)(uintptr_t)43);
    for (i = 0; i < n; i++) h[i] = CreateThread(0, 0, tls_proc, (void *)(uintptr_t)i, 0, 0);
    Sleep(20);
    SetEvent(tls_go);
    sum = join_all(h, n);
    CloseHandle(tls_go);
    if (*tls_slot() != 42 || (int)(uintptr_t)TlsGetValue(tls_index2) != 43) return -1;
    return sum;
}

/* ---- events: strict alternation ------------------------------------------------ */

static HANDLE ping, pong;
static volatile int pp_count, pp_bad;

static DWORD __stdcall pp_proc(void *arg)
{
    int i, n = (int)(uintptr_t)arg;
    for (i = 0; i < n; i++) {
        WaitForSingleObject(ping, INFINITE);
        if (pp_count != 2 * i + 1) pp_bad++;
        pp_count++;
        SetEvent(pong);
    }
    return 0;
}

int __cdecl th_pingpong(int n)
{
    HANDLE h;
    int i;
    ping = CreateEventA(0, 0, 0, 0);
    pong = CreateEventA(0, 0, 0, 0);
    pp_count = pp_bad = 0;
    h = CreateThread(0, 0, pp_proc, (void *)(uintptr_t)n, 0, 0);
    for (i = 0; i < n; i++) {
        if (pp_count != 2 * i) pp_bad++;
        pp_count++;
        SetEvent(ping);
        WaitForSingleObject(pong, INFINITE);
    }
    join_all(&h, 1);
    CloseHandle(ping);
    CloseHandle(pong);
    return pp_bad ? -pp_bad : pp_count;
}

/* ---- a semaphore, a mutex, timeouts ---------------------------------------------- */

static HANDLE sem, mtx;
static volatile int sem_taken;

static DWORD __stdcall sem_proc(void *arg)
{
    (void)arg;
    for (;;) {
        WaitForSingleObject(sem, INFINITE);
        WaitForSingleObject(mtx, INFINITE);
        if (sem_taken < 0) { ReleaseMutex(mtx); return 0; }
        sem_taken++;
        ReleaseMutex(mtx);
    }
}

static DWORD __stdcall timeout_proc(void *arg)
{
    /* the creator holds the mutex */
    (void)arg;
    return WaitForSingleObject(mtx, 30);
}

/* items handed to 3 workers through a semaphore; then a wait that times out */
int __cdecl th_semaphore(int items)
{
    HANDLE h[3], t;
    DWORD code = 0;
    int i, got;
    sem = CreateSemaphoreA(0, 0, 1000, 0);
    mtx = CreateMutexA(0, 0, 0);
    sem_taken = 0;
    for (i = 0; i < 3; i++) h[i] = CreateThread(0, 0, sem_proc, 0, 0, 0);
    for (i = 0; i < items; i++) ReleaseSemaphore(sem, 1, 0);
    for (i = 0; i < 2000 && sem_taken < items; i++) Sleep(1);
    got = sem_taken;
    WaitForSingleObject(mtx, INFINITE);
    if (WaitForSingleObject(mtx, 0) != 0) got = -1;     /* its owner may take it again */
    ReleaseMutex(mtx);
    sem_taken = -1;                                     /* tells the workers to end */
    t = CreateThread(0, 0, timeout_proc, 0, 0, 0);
    WaitForSingleObject(t, INFINITE);
    GetExitCodeThread(t, &code);
    CloseHandle(t);
    if (code != WAIT_TIMEOUT) got = -2;
    ReleaseMutex(mtx);
    ReleaseSemaphore(sem, 3, 0);
    if (join_all(h, 3) != 0) got = -3;
    if (WaitForSingleObject(sem, 0) != WAIT_TIMEOUT) got = -4;
    CloseHandle(sem);
    CloseHandle(mtx);
    return got;
}

/* ---- thread exit codes ---------------------------------------------------------------- */

static void __cdecl deep_exit(int depth)
{
    volatile int pad[4];
    pad[0] = depth;
    if (pad[0] > 0) deep_exit(pad[0] - 1);
    else ExitThread(77);
}

static volatile int exit_after;
static DWORD __stdcall exit_proc(void *arg)
{
    (void)arg;
    deep_exit(5);
    exit_after = 1;             /* never reached */
    return 1;
}

/* A thread made suspended is still active; resumed, it ends from inside a
 * nested call with ExitThread(77). */
int __cdecl th_exit(void)
{
    DWORD code = 0, id = 0;
    HANDLE h = CreateThread(0, 0, exit_proc, 0, 4 /* CREATE_SUSPENDED */, &id);
    exit_after = 0;
    if (!h || !id || id == GetCurrentThreadId()) return -1;
    Sleep(5);
    if (WaitForSingleObject(h, 0) != WAIT_TIMEOUT) return -2;
    GetExitCodeThread(h, &code);
    if (code != STILL_ACTIVE) return -3;
    if (ResumeThread(h) != 1) return -4;
    if (WaitForSingleObject(h, INFINITE) != 0) return -5;
    GetExitCodeThread(h, &code);
    CloseHandle(h);
    if (exit_after) return -6;
    return (int)code;
}

/* ---- for host threads: called from several at once ------------------------------------ */

/* Adds iters to a shared counter under the DLL's critical section, and
 * checks that this thread's TLS stays its own. Returns the thread's id,
 * or 0 when its TLS changed. */
int __cdecl th_work(int iters, int tag)
{
    int i;
    if (*tls_slot() != 1234 && *tls_slot() != tag) return 0;
    *tls_slot() = tag;
    for (i = 0; i < iters; i++) {
        int v;
        EnterCriticalSection(&work_cs);
        v = work_shared;
        Sleep(0);
        work_shared = v + 1;
        LeaveCriticalSection(&work_cs);
    }
    if (*tls_slot() != tag) return 0;
    return (int)GetCurrentThreadId();
}
int __cdecl th_work_total(void) { return work_shared; }

/* ---- a host function that blocks ---------------------------------------------------- */

typedef int (__cdecl *host_fn)(int);
static host_fn blk_set;

static DWORD __stdcall blk_proc(void *arg)
{
    (void)arg;
    Sleep(20);
    return (DWORD)blk_set(1);
}

/* wait_fn returns once set_fn was called, which only another thread does */
int __cdecl th_blocking(host_fn wait_fn, host_fn set_fn)
{
    HANDLE h;
    int r;
    blk_set = set_fn;
    h = CreateThread(0, 0, blk_proc, 0, 0, 0);
    r = wait_fn(0);
    return r + join_all(&h, 1);
}

/* ---- threads that never end -------------------------------------------------------------- */

static volatile unsigned forever_count;
static DWORD __stdcall forever_spin(void *arg) { (void)arg; while (forever_count != 0xFFFFFFFFu) forever_count += 2; return 0; }
static DWORD __stdcall forever_wait(void *arg) { WaitForSingleObject((HANDLE)arg, INFINITE); return 0; }
static DWORD __stdcall forever_sleep(void *arg) { (void)arg; Sleep(INFINITE); return 0; }

/* Leaves three threads behind: one spins, one waits for an event nobody
 * sets, one sleeps for ever. */
int __cdecl th_leave_running(void)
{
    int n = 0;
    if (CreateThread(0, 0, forever_spin, 0, 0, 0)) n++;
    if (CreateThread(0, 0, forever_wait, CreateEventA(0, 1, 0, 0), 0, 0)) n++;
    if (CreateThread(0, 0, forever_sleep, 0, 0, 0)) n++;
    Sleep(5);
    return n;
}

/* ---- one thread only ------------------------------------------------------------------ */

/* What a single-threaded DLL does with these functions; nothing here may
 * wait or make the process multithreaded. Returns 0, or the failed step. */
int __cdecl th_single(void)
{
    CRITICAL_SECTION c;
    HANDLE e, m;
    InitializeCriticalSection(&c);
    EnterCriticalSection(&c);
    EnterCriticalSection(&c);
    if (!TryEnterCriticalSection(&c)) return 1;
    LeaveCriticalSection(&c);
    LeaveCriticalSection(&c);
    LeaveCriticalSection(&c);
    if (c.lock_count != -1 || c.recursion != 0 || c.owner != 0) return 2;
    LeaveCriticalSection(&c);           /* one too many: ignored */
    if (c.lock_count != -1) return 3;
    DeleteCriticalSection(&c);
    e = CreateEventA(0, 0, 0, 0);
    if (WaitForSingleObject(e, 0) != WAIT_TIMEOUT) return 4;
    if (WaitForSingleObject(e, 50) != WAIT_TIMEOUT) return 5;
    SetEvent(e);
    if (WaitForSingleObject(e, 0) != 0) return 6;
    if (WaitForSingleObject(e, 0) != WAIT_TIMEOUT) return 7;     /* auto reset */
    m = CreateMutexA(0, 1, 0);
    if (WaitForSingleObject(m, INFINITE) != 0) return 8;
    ReleaseMutex(m);
    ReleaseMutex(m);
    Sleep(10);
    CloseHandle(e);
    CloseHandle(m);
    return 0;
}
