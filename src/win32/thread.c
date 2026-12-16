/*
 * The built-in Windows imports for threads: CreateThread and the CRT's
 * _beginthread, the objects a thread can wait for (threads, events,
 * mutexes, semaphores), critical sections and Sleep.
 *
 * Written from Microsoft's public API documentation; no code comes from
 * other Windows reimplementations.
 *
 * Guest threads take turns (loader/thread.c): the thread that runs one of
 * these functions holds the process, so the objects need no locks of their
 * own. A function that has to wait gives the process up with
 * b32_proc_block and looks again when something changed
 * (b32_proc_notify). While the process has only one thread nothing can
 * change during a wait, so a wait that would never end returns at once
 * instead, as it did when guests were single-threaded.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#include "win32.h"

#define FN(name) static void name(b32_process *p, void *u, const b32_val *a, b32_val *r)
#define USE b32_win32 *w = (b32_win32 *)u; (void)p; (void)a; (void)r; (void)w

#define INFINITE_MS     0xFFFFFFFFu
#define WAIT_TIMEOUT    258u
#define WAIT_FAILED     0xFFFFFFFFu
#define WAIT_ABANDONED  0x80u
#define STILL_ACTIVE    259u
#define CUR_THREAD      0xFFFFFFFEu     /* GetCurrentThread's pseudo handle */
#define CREATE_SUSPENDED 4u
#define MAX_WAIT        64

static int dead(b32_process *p) { return (p->cur->cpu->stop_req & B32_STOP_DEAD) != 0; }

/* ---- threads -------------------------------------------------------------------------- */

static b32_thread *thread_of(b32_win32 *w, uint32_t h)
{
    w32_handle *e;
    if (h == CUR_THREAD) return w->p->cur;
    e = w32_handle_get(w, h, H_THREAD);
    return e ? e->u.thread : NULL;
}

static uint32_t new_thread(b32_win32 *w, uint32_t start, uint32_t arg, uint32_t stack, uint32_t flags,
                           int cdecl_start, uint32_t tid_out)
{
    uint32_t h = w32_handle_new(w, H_THREAD);
    b32_thread *t;
    if (!h) { w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return 0; }
    t = b32_proc_thread_create(w->p, start, arg, stack, (flags & CREATE_SUSPENDED) != 0, cdecl_start);
    if (!t) {
        w32_handle_get(w, h, H_THREAD)->type = H_FREE;
        w32_set_last_error(w, W32_ERROR_NOT_ENOUGH_MEMORY);
        return 0;
    }
    w32_handle_get(w, h, H_THREAD)->u.thread = t;
    if (tid_out) w32_wr32(w, tid_out, t->tid);
    return h;
}

/* CreateThread(security, stack size, start, parameter, flags, &id) */
FN(k_CreateThread) { USE; r->u = new_thread(w, a[2].p, a[3].u, a[1].u, a[4].u, 0, a[5].p); }
/* _beginthreadex(security, stack size, start, arg, flags, &id): 0 on failure */
FN(c_beginthreadex) { USE; r->u = new_thread(w, a[2].p, a[3].u, a[1].u, a[4].u, 0, a[5].p); }
/* _beginthread(start, stack size, arg): start is cdecl; -1 on failure */
FN(c_beginthread)
{
    USE;
    r->u = new_thread(w, a[0].p, a[2].u, a[1].u, 0, 1, 0);
    if (!r->u) r->u = 0xFFFFFFFFu;
}

static void exit_thread(b32_win32 *w, uint32_t code, const char *how)
{
    if (b32_proc_thread_exit(w->p, code)) return;
    /* the first thread, or a host thread: there is nothing to return to */
    b32_proc_error(w->p, "the guest called %s(%u) on a thread it did not make", how, (unsigned)code);
    b32_cpu_request_exit(w->p->cpu, B32_EXIT_HOST);
}
FN(k_ExitThread) { USE; exit_thread(w, a[0].u, "ExitThread"); }
FN(c_endthreadex) { USE; exit_thread(w, a[0].u, "_endthreadex"); }
FN(c_endthread) { USE; exit_thread(w, 0, "_endthread"); }

FN(k_TerminateThread)
{
    b32_thread *t;
    USE;
    t = thread_of(w, a[0].u);
    if (!t) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    if (t->kind == 1) b32_proc_thread_kill(p, t, a[1].u);
    r->i = 1;
}

FN(k_GetExitCodeThread)
{
    b32_thread *t;
    USE;
    t = thread_of(w, a[0].u);
    if (!t) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    w32_wr32(w, a[1].p, t->state == B32_THREAD_DONE ? t->exit_code : STILL_ACTIVE);
    r->i = 1;
}

FN(k_ResumeThread)
{
    b32_thread *t;
    USE;
    t = thread_of(w, a[0].u);
    if (!t) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); r->u = 0xFFFFFFFFu; return; }
    r->u = (uint32_t)b32_proc_thread_resume(p, t);
}

/* Only a thread that has not started yet can be held back: one that runs
 * is stopped by nothing but its own waits. */
FN(k_SuspendThread)
{
    b32_thread *t;
    USE;
    t = thread_of(w, a[0].u);
    if (!t || t->state != B32_THREAD_NEW) {
        w32_set_last_error(w, t ? W32_ERROR_NOT_SUPPORTED : W32_ERROR_INVALID_HANDLE);
        r->u = 0xFFFFFFFFu;
        return;
    }
    r->u = (uint32_t)t->suspend++;
}

FN(k_GetCurrentThread) { USE; r->u = CUR_THREAD; }
FN(k_GetThreadPriority) { USE; r->i = 0; }       /* THREAD_PRIORITY_NORMAL */
FN(k_ReturnTrue) { USE; r->i = 1; }

/* ---- Sleep ---------------------------------------------------------------------------- */

static void sleep_ms(b32_win32 *w, uint32_t ms)
{
    b32_process *p = w->p;
    uint64_t end;
    if (!p->mt) return;         /* one thread: nothing to wait for */
    if (ms == 0) { b32_proc_sleep(p, 0); return; }
    if (ms != INFINITE_MS) { b32_proc_sleep(p, (uint64_t)ms * 1000u); return; }
    /* forever: until the thread or the process ends */
    end = B32_FOREVER;
    while (!dead(p)) b32_proc_block(p, end);
}
FN(k_Sleep) { USE; sleep_ms(w, a[0].u); }
FN(k_SleepEx) { USE; sleep_ms(w, a[0].u); r->u = 0; }
FN(k_SwitchToThread) { USE; if (p->mt) { b32_proc_sleep(p, 0); r->i = 1; } }

/* ---- waiting -------------------------------------------------------------------------- */

/* Whether thread `me` would get the object now. A handle that is not one
 * of these (a file, a closed handle) counts as signalled, as every wait
 * was before guests had threads. */
static int ready(w32_handle *e, b32_thread *me)
{
    if (!e) return 1;
    switch (e->type) {
    case H_EVENT: return e->u.event.set;
    case H_MUTEX: return !e->u.mutex.owner || e->u.mutex.owner == me;
    case H_SEMAPHORE: return e->u.sem.count > 0;
    case H_THREAD: return e->u.thread->state == B32_THREAD_DONE;
    default: return 1;
    }
}
static void acquire(w32_handle *e, b32_thread *me)
{
    if (!e) return;
    if (e->type == H_EVENT) { if (!e->u.event.manual) e->u.event.set = 0; }
    else if (e->type == H_MUTEX) { e->u.mutex.owner = me; e->u.mutex.count++; }
    else if (e->type == H_SEMAPHORE) e->u.sem.count--;
}

static uint32_t wait_many(b32_win32 *w, const uint32_t *h, unsigned n, int all, uint32_t ms)
{
    b32_process *p = w->p;
    b32_thread *me = p->cur;
    uint64_t end = ms == INFINITE_MS ? B32_FOREVER : b32_hclock_us() + (uint64_t)ms * 1000u;
    for (;;) {
        unsigned i, nready = 0, first = n;
        /* handles are looked up again each time: one may have been closed */
        for (i = 0; i < n; i++) {
            /* the calling thread itself (GetCurrentThread) never ends first */
            if (h[i] != CUR_THREAD && ready(w32_handle_get(w, h[i], H_FREE), me)) {
                nready++;
                if (first == n) first = i;
            }
        }
        if (all ? nready == n : first < n) {
            if (all) for (i = 0; i < n; i++) acquire(w32_handle_get(w, h[i], H_FREE), me);
            else acquire(w32_handle_get(w, h[first], H_FREE), me);
            return all ? 0 : first;
        }
        if (ms == 0) return WAIT_TIMEOUT;
        if (!p->mt) {
            /* nobody else can signal it */
            if (ms != INFINITE_MS) return WAIT_TIMEOUT;
            b32_proc_log(p, B32_LOG_WARN, "a wait that only another thread could end, in a process with one thread: treated as signalled");
            return 0;
        }
        if (dead(p)) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return WAIT_FAILED; }
        if (end == B32_FOREVER) {
            b32_proc_block(p, B32_FOREVER);
        } else {
            uint64_t now = b32_hclock_us();
            if (now >= end) return WAIT_TIMEOUT;
            b32_proc_block(p, end - now);
        }
    }
}

FN(k_WaitForSingleObject) { uint32_t h; USE; h = a[0].u; r->u = wait_many(w, &h, 1, 0, a[1].u); }
/* WaitForMultipleObjects(count, handles, wait all, ms) */
FN(k_WaitForMultipleObjects)
{
    uint32_t h[MAX_WAIT];
    uint8_t *q;
    USE;
    if (a[0].u == 0 || a[0].u > MAX_WAIT) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); r->u = WAIT_FAILED; return; }
    q = w32_rd(w, a[1].p, 4 * a[0].u);
    if (!q) return;
    memcpy(h, q, 4 * a[0].u);
    r->u = wait_many(w, h, a[0].u, a[2].i != 0, a[3].u);
}

/* ---- events, mutexes, semaphores ------------------------------------------------------ */

/* CreateEvent(security, manual reset, initial state, name). Names are not
 * kept: every call makes a new object. */
FN(k_CreateEvent)
{
    w32_handle *e;
    USE;
    r->u = w32_handle_new(w, H_EVENT);
    e = w32_handle_get(w, r->u, H_EVENT);
    if (!e) { w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return; }
    e->u.event.manual = a[1].i != 0;
    e->u.event.set = a[2].i != 0;
    w32_set_last_error(w, 0);
}
FN(k_SetEvent)
{
    w32_handle *e;
    USE;
    e = w32_handle_get(w, a[0].u, H_EVENT);
    if (!e) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    e->u.event.set = 1;
    b32_proc_notify(p);
    r->i = 1;
}
FN(k_ResetEvent)
{
    w32_handle *e;
    USE;
    e = w32_handle_get(w, a[0].u, H_EVENT);
    if (!e) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    e->u.event.set = 0;
    r->i = 1;
}

/* CreateMutex(security, initial owner, name) */
FN(k_CreateMutex)
{
    w32_handle *e;
    USE;
    r->u = w32_handle_new(w, H_MUTEX);
    e = w32_handle_get(w, r->u, H_MUTEX);
    if (!e) { w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return; }
    if (a[1].i) { e->u.mutex.owner = p->cur; e->u.mutex.count = 1; }
    w32_set_last_error(w, 0);
}
FN(k_ReleaseMutex)
{
    w32_handle *e;
    USE;
    e = w32_handle_get(w, a[0].u, H_MUTEX);
    if (!e) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    if (e->u.mutex.owner != p->cur) {
        /* ERROR_NOT_OWNER; with one thread, as before: nothing to release */
        if (p->mt) { w32_set_last_error(w, 288); return; }
        r->i = 1;
        return;
    }
    if (--e->u.mutex.count == 0) { e->u.mutex.owner = NULL; b32_proc_notify(p); }
    r->i = 1;
}

/* CreateSemaphore(security, initial count, maximum, name) */
FN(k_CreateSemaphore)
{
    w32_handle *e;
    USE;
    if (a[2].i <= 0 || a[1].i < 0 || a[1].i > a[2].i) { w32_set_last_error(w, W32_ERROR_INVALID_PARAMETER); return; }
    r->u = w32_handle_new(w, H_SEMAPHORE);
    e = w32_handle_get(w, r->u, H_SEMAPHORE);
    if (!e) { w32_set_last_error(w, W32_ERROR_TOO_MANY_OPEN_FILES); return; }
    e->u.sem.count = a[1].i;
    e->u.sem.max = a[2].i;
    w32_set_last_error(w, 0);
}
/* ReleaseSemaphore(handle, count, &previous) */
FN(k_ReleaseSemaphore)
{
    w32_handle *e;
    USE;
    e = w32_handle_get(w, a[0].u, H_SEMAPHORE);
    if (!e) { w32_set_last_error(w, W32_ERROR_INVALID_HANDLE); return; }
    if (a[1].i <= 0 || a[1].i > e->u.sem.max - e->u.sem.count) {
        w32_set_last_error(w, 298);      /* ERROR_TOO_MANY_POSTS */
        return;
    }
    if (a[2].p) w32_wr32(w, a[2].p, (uint32_t)e->u.sem.count);
    e->u.sem.count += a[1].i;
    b32_proc_notify(p);
    r->i = 1;
}

/* A thread that ends gives up its mutexes (waiters would see them as
 * abandoned on Windows; here they simply get them). */
static void on_thread_exit(b32_process *p, b32_thread *t)
{
    b32_win32 *w = p->win32;
    unsigned i;
    if (!w) return;
    for (i = 0; i < W32_MAX_HANDLES; i++) {
        w32_handle *e = &w->handles[i];
        if (e->type == H_MUTEX && e->u.mutex.owner == t) { e->u.mutex.owner = NULL; e->u.mutex.count = 0; }
    }
}

/* ---- critical sections ---------------------------------------------------------------- */

/* The guest's CRITICAL_SECTION, 24 bytes: DebugInfo, LockCount (-1 when
 * free, one more for the owner and for each time it entered again),
 * RecursionCount, OwningThread (a thread id), LockSemaphore (here: not 0
 * once a thread had to wait for it), SpinCount.
 *
 * Entering and leaving do nothing at all, as before guests had threads,
 * while nothing suggests the process will ever have a second thread
 * (b32_process.may_thread): a single-threaded DLL that locks around every
 * call (Lua's allocator does, 380,000 times in the benchmark) pays nothing
 * for it. A DLL that imports CreateThread or _beginthread(ex) gets the
 * record from its first call. Only a host thread that attaches turns a
 * process multithreaded without that warning; sections the first thread
 * holds at that moment are not known to be held. */
enum { CS_LOCK = 4, CS_REC = 8, CS_OWNER = 12, CS_WAIT = 16, CS_SIZE = 24 };

static uint32_t cs32(const uint8_t *q, unsigned off) { uint32_t v; memcpy(&v, q + off, 4); return v; }
static void cs_set(uint8_t *q, unsigned off, uint32_t v) { memcpy(q + off, &v, 4); }

FN(k_InitializeCriticalSection)
{
    uint8_t *q;
    USE;
    q = w32_wr(w, a[0].p, CS_SIZE);
    if (!q) return;
    memset(q, 0, CS_SIZE);
    cs_set(q, CS_LOCK, 0xFFFFFFFFu);
    r->i = 1;
}

/* The section's bytes, when they lie in one page the guest may write and
 * that holds no translated code: the usual case, without w32_wr's walk. */
static uint8_t *cs_fast(b32_win32 *w, uint32_t cs)
{
    const b32_mem *m = w->p->mem;
    if ((cs & 0xFFFu) > 0x1000u - CS_SIZE) return NULL;
    if ((m->pflags[cs >> 12] & (B32_PF_W | B32_PF_CODE)) != B32_PF_W) return NULL;
    return m->base + cs;
}

/* 1 when the calling thread owns the section afterwards */
static int cs_enter(b32_win32 *w, uint32_t cs, int wait)
{
    b32_process *p = w->p;
    uint32_t me = p->cur->tid;
    for (;;) {
        uint8_t *q = cs_fast(w, cs);
        if (!q) q = w32_wr(w, cs, CS_SIZE);
        uint32_t owner;
        if (!q) return 0;
        owner = cs32(q, CS_OWNER);
        if (owner == me) {
            cs_set(q, CS_REC, cs32(q, CS_REC) + 1);
            cs_set(q, CS_LOCK, cs32(q, CS_LOCK) + 1);
            return 1;
        }
        /* with one thread any other owner is a section that was never
         * initialised, or copied: take it, as every enter did before */
        if (!owner || !p->mt) {
            cs_set(q, CS_OWNER, me);
            cs_set(q, CS_REC, 1);
            cs_set(q, CS_LOCK, 0);
            return 1;
        }
        if (!wait || dead(p)) return 0;
        cs_set(q, CS_WAIT, 1);
        b32_proc_block(p, B32_FOREVER);
    }
}

FN(k_EnterCriticalSection) { USE; if (p->may_thread) cs_enter(w, a[0].p, 1); }
FN(k_TryEnterCriticalSection) { USE; r->i = p->may_thread ? cs_enter(w, a[0].p, 0) : 1; }
static void cs_leave(b32_win32 *w, uint32_t cs)
{
    b32_process *p = w->p;
    uint8_t *q;
    uint32_t rec;
    if (!p->may_thread) return;
    q = cs_fast(w, cs);
    if (!q) q = w32_wr(w, cs, CS_SIZE);
    if (!q || cs32(q, CS_OWNER) != p->cur->tid) return;    /* not its owner: nothing, as before */
    rec = cs32(q, CS_REC) - 1;
    cs_set(q, CS_REC, rec);
    cs_set(q, CS_LOCK, cs32(q, CS_LOCK) - 1);
    if (rec) return;
    cs_set(q, CS_OWNER, 0);
    if (cs32(q, CS_WAIT)) { cs_set(q, CS_WAIT, 0); b32_proc_notify(p); }
}
FN(k_LeaveCriticalSection) { USE; cs_leave(w, a[0].p); }
FN(k_DeleteCriticalSection)
{
    uint8_t *q;
    USE;
    q = w32_wr(w, a[0].p, CS_SIZE);
    if (!q) return;
    if (cs32(q, CS_WAIT)) b32_proc_notify(p);
    memset(q, 0, CS_SIZE);
    cs_set(q, CS_LOCK, 0xFFFFFFFFu);
}


/* ---- slim reader/writer locks and condition variables ------------------------------------ */

/* The guest's SRWLOCK, one pointer: 0 when free; SRW_EXCL plus the owner's
 * thread id while one thread holds it exclusively; otherwise the number
 * of shared holders. SRW_WAIT says some thread waits for it. Unlike
 * critical sections these locks are not recursive, and a thread that
 * takes one it already holds waits for ever on Windows: with one thread
 * that would be a hang, so it is logged and let through. */
#define SRW_EXCL 0x80000000u
#define SRW_WAIT 0x40000000u
#define SRW_MASK 0x3FFFFFFFu

static int srw_take(b32_win32 *w, uint32_t lock, int excl, int wait)
{
    b32_process *p = w->p;
    for (;;) {
        uint32_t v, held;
        uint8_t *q = w32_wr(w, lock, 4);
        if (!q) return 0;
        memcpy(&v, q, 4);
        held = v & ~SRW_WAIT;
        if (excl ? held == 0 : !(held & SRW_EXCL)) {
            v = (v & SRW_WAIT) | (excl ? SRW_EXCL | (p->cur->tid & SRW_MASK) : held + 1);
            memcpy(q, &v, 4);
            return 1;
        }
        if (!wait) return 0;
        if (!p->mt || dead(p)) {
            b32_proc_log(p, B32_LOG_WARN, "an SRW lock that only another thread could release, in a process with one thread: let through");
            return 1;
        }
        v |= SRW_WAIT;
        memcpy(q, &v, 4);
        b32_proc_block(p, B32_FOREVER);
    }
}
static void srw_release(b32_win32 *w, uint32_t lock, int excl)
{
    uint32_t v;
    uint8_t *q = w32_wr(w, lock, 4);
    if (!q) return;
    memcpy(&v, q, 4);
    if (excl || (v & SRW_EXCL)) v &= SRW_WAIT;
    else if (v & SRW_MASK) v--;
    if (v == SRW_WAIT) {
        v = 0;
        b32_proc_notify(w->p);
    }
    memcpy(q, &v, 4);
}

FN(k_InitializeSRWLock) { USE; w32_wr32(w, a[0].p, 0); }
FN(k_AcquireSRWLockExclusive) { USE; srw_take(w, a[0].p, 1, 1); }
FN(k_AcquireSRWLockShared) { USE; srw_take(w, a[0].p, 0, 1); }
FN(k_TryAcquireSRWLockExclusive) { USE; r->i = srw_take(w, a[0].p, 1, 0); }
FN(k_TryAcquireSRWLockShared) { USE; r->i = srw_take(w, a[0].p, 0, 0); }
FN(k_ReleaseSRWLockExclusive) { USE; srw_release(w, a[0].p, 1); }
FN(k_ReleaseSRWLockShared) { USE; srw_release(w, a[0].p, 0); }

/* The guest's CONDITION_VARIABLE, one pointer: a count of wakes. A sleeper
 * waits until the count moves or its time is up; a wake of one thread
 * wakes them all, which the API allows (sleepers must check their
 * condition again anyway). */
static int cv_sleep(b32_win32 *w, uint32_t cv, uint32_t ms)
{
    b32_process *p = w->p;
    uint64_t end = ms == INFINITE_MS ? B32_FOREVER : b32_hclock_us() + (uint64_t)ms * 1000u;
    uint32_t gen = w32_rd32(w, cv);
    if (!p->mt) {
        /* nobody else can wake it */
        if (ms == INFINITE_MS)
            b32_proc_log(p, B32_LOG_WARN, "a condition variable only another thread could wake, in a process with one thread: woken");
        else { w32_set_last_error(w, 1460); return 0; }   /* ERROR_TIMEOUT */
        return 1;
    }
    for (;;) {
        uint64_t now;
        if (w32_rd32(w, cv) != gen) return 1;
        if (dead(p)) return 1;
        now = b32_hclock_us();
        if (end != B32_FOREVER && now >= end) { w32_set_last_error(w, 1460); return 0; }
        b32_proc_block(p, end == B32_FOREVER ? B32_FOREVER : end - now);
    }
}
static void cv_wake(b32_win32 *w, uint32_t cv)
{
    w32_wr32(w, cv, w32_rd32(w, cv) + 1);
    b32_proc_notify(w->p);
}

FN(k_InitializeConditionVariable) { USE; w32_wr32(w, a[0].p, 0); }
FN(k_WakeConditionVariable) { USE; cv_wake(w, a[0].p); }
/* SleepConditionVariableCS(cv, section, ms) */
FN(k_SleepConditionVariableCS)
{
    USE;
    cs_leave(w, a[1].p);
    r->i = cv_sleep(w, a[0].p, a[2].u);
    if (p->may_thread) cs_enter(w, a[1].p, 1);
}
/* SleepConditionVariableSRW(cv, lock, ms, flags): CONDITION_VARIABLE_LOCKMODE_SHARED is 1 */
FN(k_SleepConditionVariableSRW)
{
    int excl;
    USE;
    excl = !(a[3].u & 1);
    srw_release(w, a[1].p, excl);
    r->i = cv_sleep(w, a[0].p, a[2].u);
    srw_take(w, a[1].p, excl, 1);
}

/* ---- tables --------------------------------------------------------------------------- */

#define S B32_STDCALL
#define C B32_CDECL

static const w32_export kernel32[] = {
    { "CreateThread", "u(puppup)", S, k_CreateThread },
    { "ExitThread", "v(u)", S, k_ExitThread },
    { "TerminateThread", "i(uu)", S, k_TerminateThread },
    { "GetExitCodeThread", "i(up)", S, k_GetExitCodeThread },
    { "ResumeThread", "u(u)", S, k_ResumeThread },
    { "SuspendThread", "u(u)", S, k_SuspendThread },
    { "GetCurrentThread", "u()", S, k_GetCurrentThread },
    { "GetThreadPriority", "i(u)", S, k_GetThreadPriority },
    { "SetThreadPriority", "i(ui)", S, k_ReturnTrue },
    { "SetThreadPriorityBoost", "i(ui)", S, k_ReturnTrue },
    { "SetThreadAffinityMask", "u(uu)", S, k_ReturnTrue },
    { "Sleep", "v(u)", S, k_Sleep },
    { "SleepEx", "u(ui)", S, k_SleepEx },
    { "SwitchToThread", "i()", S, k_SwitchToThread },
    { "WaitForSingleObject", "u(uu)", S, k_WaitForSingleObject },
    { "WaitForSingleObjectEx", "u(uui)", S, k_WaitForSingleObject },
    { "WaitForMultipleObjects", "u(upiu)", S, k_WaitForMultipleObjects },
    { "WaitForMultipleObjectsEx", "u(upiui)", S, k_WaitForMultipleObjects },
    { "CreateEventA", "u(piip)", S, k_CreateEvent },
    { "CreateEventW", "u(piip)", S, k_CreateEvent },
    { "SetEvent", "i(u)", S, k_SetEvent },
    { "ResetEvent", "i(u)", S, k_ResetEvent },
    { "CreateMutexA", "u(pip)", S, k_CreateMutex },
    { "CreateMutexW", "u(pip)", S, k_CreateMutex },
    { "ReleaseMutex", "i(u)", S, k_ReleaseMutex },
    { "CreateSemaphoreA", "u(piip)", S, k_CreateSemaphore },
    { "CreateSemaphoreW", "u(piip)", S, k_CreateSemaphore },
    { "ReleaseSemaphore", "i(uip)", S, k_ReleaseSemaphore },
    { "InitializeCriticalSection", "v(p)", S, k_InitializeCriticalSection },
    { "InitializeCriticalSectionAndSpinCount", "i(pu)", S, k_InitializeCriticalSection },
    { "InitializeCriticalSectionEx", "i(puu)", S, k_InitializeCriticalSection },
    { "EnterCriticalSection", "v(p)", S, k_EnterCriticalSection },
    { "TryEnterCriticalSection", "i(p)", S, k_TryEnterCriticalSection },
    { "LeaveCriticalSection", "v(p)", S, k_LeaveCriticalSection },
    { "DeleteCriticalSection", "v(p)", S, k_DeleteCriticalSection },
    { "InitializeSRWLock", "v(p)", S, k_InitializeSRWLock },
    { "AcquireSRWLockExclusive", "v(p)", S, k_AcquireSRWLockExclusive },
    { "AcquireSRWLockShared", "v(p)", S, k_AcquireSRWLockShared },
    { "TryAcquireSRWLockExclusive", "i(p)", S, k_TryAcquireSRWLockExclusive },
    { "TryAcquireSRWLockShared", "i(p)", S, k_TryAcquireSRWLockShared },
    { "ReleaseSRWLockExclusive", "v(p)", S, k_ReleaseSRWLockExclusive },
    { "ReleaseSRWLockShared", "v(p)", S, k_ReleaseSRWLockShared },
    { "InitializeConditionVariable", "v(p)", S, k_InitializeConditionVariable },
    { "WakeConditionVariable", "v(p)", S, k_WakeConditionVariable },
    { "WakeAllConditionVariable", "v(p)", S, k_WakeConditionVariable },
    { "SleepConditionVariableCS", "i(ppu)", S, k_SleepConditionVariableCS },
    { "SleepConditionVariableSRW", "i(ppuu)", S, k_SleepConditionVariableSRW }
};

static const w32_export crt[] = {
    { "_beginthread", "u(pup)", C, c_beginthread },
    { "_beginthreadex", "u(pupupp)", C, c_beginthreadex },
    { "_endthread", "v()", C, c_endthread },
    { "_endthreadex", "v(u)", C, c_endthreadex }
};

void w32_thread_init(b32_win32 *w)
{
    static const char *const crt_names[] = { "msvcrt", "msvcrtd", "msvcr70", "msvcr71", "crtdll" };
    size_t i;
    /* the two tables start with the functions that make threads */
    for (i = 0; i < sizeof kernel32 / sizeof kernel32[0]; i++) {
        w32_register(w, "kernel32", &kernel32[i], 1);
        if (i == 0) b32_proc_last_import_makes_threads(w->p);
    }
    for (i = 0; i < sizeof crt_names / sizeof crt_names[0]; i++) {
        size_t k;
        for (k = 0; k < sizeof crt / sizeof crt[0]; k++) {
            w32_register(w, crt_names[i], &crt[k], 1);
            if (k < 2) b32_proc_last_import_makes_threads(w->p);
        }
    }
    w->p->thread_exit_hook = on_thread_exit;
}
