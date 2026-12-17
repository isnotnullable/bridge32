/*
 * Threads of the guest.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 *
 * A process starts with one thread and, while it has only that one, runs
 * exactly as a single-threaded process always did: nothing here is used
 * but two counters. The second thread (the guest's CreateThread, or a host
 * thread that attaches) makes the process multithreaded, for good.
 *
 * From then on the threads take turns. Each guest thread is a host thread
 * with its own b32_cpu (registers, translated code), guest stack, TEB and
 * TLS blocks, and one of them at a time holds the process: it alone runs
 * guest code and the library's own code, so the memory map, the heap, the
 * Windows layer and every instruction stay as they are, with no locks of
 * their own, and an instruction is atomic whether or not it says lock. A
 * thread gives the process up when it waits (b32_proc_block, b32_proc_sleep,
 * and through them Sleep, WaitForSingleObject, a critical section that is
 * taken), when its time slice ends and another thread wants to run, and
 * when its call into the process returns. Guest threads therefore never
 * run in parallel; that is a later step (see ROADMAP.md).
 */
#include "process.h"

#include <stdlib.h>

/* Guest instructions a thread runs before it lets another thread in:
 * around a millisecond of translated code. */
#define B32_SLICE 2000000u
#define B32_HOST_STACK (4u << 20)

struct b32_sched {
    b32_hlock m;
    b32_hcond turn;       /* the process was given up */
    b32_hcond ev;         /* b32_proc_notify */
    int held;             /* some thread holds the process */
    int waiters;          /* threads that want it */
    unsigned switches;    /* times it was taken */
    int live;             /* threads the guest made whose host thread still runs */
};

/* ---- which guest thread the calling host thread is -------------------------------- */

#define MAX_ATTACH 16
static B32_THREAD_LOCAL struct { uint64_t uid; b32_thread *t; } tl_att[MAX_ATTACH];

static b32_thread *tl_find(const b32_process *p)
{
    int i;
    for (i = 0; i < MAX_ATTACH; i++)
        if (tl_att[i].t && tl_att[i].uid == p->uid) return tl_att[i].t;
    return NULL;
}
static int tl_set(const b32_process *p, b32_thread *t)
{
    int i;
    for (i = 0; i < MAX_ATTACH; i++) {
        if (tl_att[i].t) continue;
        tl_att[i].uid = p->uid;
        tl_att[i].t = t;
        return 1;
    }
    return 0;
}
static void tl_clear(const b32_process *p)
{
    int i;
    for (i = 0; i < MAX_ATTACH; i++)
        if (tl_att[i].t && tl_att[i].uid == p->uid) tl_att[i].t = NULL;
}
/* A host thread that never attached runs the main thread. */
static b32_thread *whoami(b32_process *p)
{
    b32_thread *t = tl_find(p);
    return t ? t : &p->main_thread;
}

/* ---- taking turns ----------------------------------------------------------------- */

static void switch_to(b32_process *p, b32_thread *t)
{
    p->cur = t;
    p->cpu = t->cpu;
    p->teb = t->teb;
}

/* with s->m held */
static void take_locked(b32_process *p, b32_thread *t)
{
    struct b32_sched *s = p->sched;
    s->waiters++;
    while (s->held) b32_hcond_wait(&s->turn, &s->m, B32_FOREVER);
    s->waiters--;
    s->held = 1;
    s->switches++;
    switch_to(p, t);
}

static void take(b32_process *p, b32_thread *t)
{
    b32_hlock_lock(&p->sched->m);
    take_locked(p, t);
    b32_hlock_unlock(&p->sched->m);
}

static void drop(b32_process *p)
{
    struct b32_sched *s = p->sched;
    b32_hlock_lock(&s->m);
    s->held = 0;
    b32_hcond_wake_all(&s->turn);
    b32_hlock_unlock(&s->m);
}

/* Lets a thread that waits for the process have it, and waits for the
 * next turn. Nothing when no thread waits. */
static void yield(b32_process *p)
{
    struct b32_sched *s = p->sched;
    b32_thread *t = p->cur;
    b32_hlock_lock(&s->m);
    if (s->waiters) {
        unsigned sw = s->switches;
        s->held = 0;
        b32_hcond_wake_all(&s->turn);
        /* until one of them has it: this thread must not win it back */
        while (s->switches == sw) b32_hcond_wait(&s->turn, &s->m, B32_FOREVER);
        take_locked(p, t);
    }
    b32_hlock_unlock(&s->m);
}

void b32_proc_enter_mt(b32_process *p)
{
    b32_thread *t = whoami(p);
    if (t->depth++ == 0) take(p, t);
}

/* Also the end of a call that began when the process had one thread. */
void b32_proc_leave_mt(b32_process *p)
{
    b32_thread *t = p->cur;
    if (--t->depth == 0) drop(p);
}

int b32_proc_block(b32_process *p, uint64_t us)
{
    struct b32_sched *s = p->sched;
    b32_thread *t = p->cur;
    int r;
    if (!p->mt) return 0;
    b32_hlock_lock(&s->m);
    s->held = 0;
    b32_hcond_wake_all(&s->turn);
    r = b32_hcond_wait(&s->ev, &s->m, us);
    take_locked(p, t);
    b32_hlock_unlock(&s->m);
    return r;
}

void b32_proc_notify(b32_process *p)
{
    if (!p->mt) return;
    b32_hlock_lock(&p->sched->m);
    b32_hcond_wake_all(&p->sched->ev);
    b32_hlock_unlock(&p->sched->m);
}

void b32_proc_sleep(b32_process *p, uint64_t us)
{
    b32_thread *t = p->cur;
    if (!p->mt) return;
    if (us == 0) { yield(p); return; }
    drop(p);
    b32_hsleep(us);
    take(p, t);
}

/* The run loop calls this when the thread's time slice is over. */
static void slice_over(b32_cpu *c, void *user)
{
    b32_process *p = (b32_process *)user;
    if (p->cur->cpu == c) yield(p);
    c->slice_end = c->stats.instructions + B32_SLICE;
}

static void arm(b32_process *p, b32_cpu *c)
{
    c->slice_fn = slice_over;
    c->slice_user = p;
    c->slice_end = c->stats.instructions + B32_SLICE;
    c->stop_req |= B32_STOP_SLICE;
    c->jit_limit = 0;       /* translated code that runs now comes back to the loop */
}

void b32_proc_go_mt(b32_process *p)
{
    /* several host threads may attach at once */
    b32_hlock_lock(&p->sched->m);
    if (p->mt) { b32_hlock_unlock(&p->sched->m); return; }
    /* the main thread is inside the process when this is its CreateThread;
     * it is not when a host thread attaches while nothing runs */
    p->sched->held = p->main_thread.depth > 0 && !p->main_thread.unlocked;
    arm(p, p->main_thread.cpu);
    p->may_thread = 1;
    p->mt = 1;
    b32_hlock_unlock(&p->sched->m);
    b32_proc_log(p, B32_LOG_INFO, "a second thread: the process is multithreaded from here on");
}

void b32_process_blocking_begin(b32_process *p)
{
    b32_thread *t;
    if (!p) return;
    t = p->mt ? whoami(p) : p->cur;
    if (t->unlocked++ == 0 && p->mt) drop(p);
}

void b32_process_blocking_end(b32_process *p)
{
    b32_thread *t;
    if (!p) return;
    t = p->mt ? whoami(p) : p->cur;
    if (t->unlocked > 0 && --t->unlocked == 0 && p->mt) take(p, t);
}

int b32_process_is_threaded(const b32_process *p) { return p ? p->mt : 0; }

/* ---- a thread's memory and CPU ---------------------------------------------------- */

static void wr32(b32_process *p, uint32_t a, uint32_t v) { b32_mem_write(p->mem, a, &v, 4); }

static uint32_t map_at(b32_process *p, uint32_t hint, uint32_t size)
{
    uint32_t a = b32_mem_find_free(p->mem, hint, size);
    if (!a || b32_mem_map(p->mem, a, size, B32_PROT_RW) != B32_OK) return 0;
    return a;
}

static void thread_teardown(b32_process *p, b32_thread *t)
{
    if (p->thread_exit_hook) p->thread_exit_hook(p, t);
    if (t->tls_array && t->tls_heap) {
        int i;
        for (i = 0; i < p->tls_count; i++) {
            uint32_t blk = 0;
            b32_mem_read(p->mem, t->tls_array + 4 * (uint32_t)i, &blk, 4);
            if (blk) b32_heap_free(p, blk);
        }
        b32_heap_free(p, t->tls_array);
    }
    if (t->errno_addr) b32_heap_free(p, t->errno_addr);
    if (t->stack_base) b32_mem_unmap(p->mem, t->stack_base, t->stack_size);
    if (t->teb) b32_mem_unmap(p->mem, t->teb, B32_PAGE_SIZE);
    t->tls_array = t->errno_addr = t->stack_base = t->teb = 0;
    if (t->cpu) {
        if (p->cpu == t->cpu) p->cpu = p->main_thread.cpu;
        b32_cpu_destroy(t->cpu);
        t->cpu = NULL;
    }
}

/* The caller holds the process. */
static int thread_setup(b32_process *p, b32_thread *t, uint32_t stack_size)
{
    uint32_t pid = 0;
    t->proc = p;
    t->call_floor = 0xFFFFFFFFu;
    t->cpu = b32_cpu_create_sibling(p->main_thread.cpu);
    if (!t->cpu) return 0;
    if (!stack_size) stack_size = p->cfg.stack_size;
    if (stack_size > (256u << 20)) stack_size = 256u << 20;
    t->stack_size = (stack_size + 0xFFFFu) & ~0xFFFFu;
    t->stack_base = map_at(p, 0x00010000u, t->stack_size);
    t->teb = map_at(p, 0x7FE00000u, B32_PAGE_SIZE);
    t->tls_array = b32_heap_alloc(p, 4 * B32_MAX_TLS_MODULES, 0, 1);
    t->tls_heap = 1;
    if (!t->stack_base || !t->teb || !t->tls_array || b32_pe_thread_tls(p, t, NULL) != B32_OK) {
        thread_teardown(p, t);
        return 0;
    }
    p->next_tid += 4;
    t->tid = p->next_tid;
    b32_mem_read(p->mem, p->main_thread.teb + TEB_PID, &pid, 4);
    wr32(p, t->teb + TEB_EXCEPTION_LIST, 0xFFFFFFFFu);
    wr32(p, t->teb + TEB_STACK_BASE, t->stack_base + t->stack_size);
    wr32(p, t->teb + TEB_STACK_LIMIT, t->stack_base);
    wr32(p, t->teb + TEB_SELF, t->teb);
    wr32(p, t->teb + TEB_PID, pid);
    wr32(p, t->teb + TEB_TID, t->tid);
    wr32(p, t->teb + TEB_TLS_POINTER, t->tls_array);
    wr32(p, t->teb + TEB_PEB, B32_PEB_ADDR);
    b32_cpu_set_seg_base(t->cpu, B32_FS, t->teb);
    t->cpu->fpu.cw = 0x027F;
    b32_cpu_set_reg(t->cpu, B32_ESP, t->stack_base + t->stack_size - 64);
    b32_cpu_set_eip(t->cpu, B32_SENTINEL_PAGE);
    arm(p, t->cpu);
    return 1;
}

static void unlink_thread(b32_process *p, b32_thread *t)
{
    b32_thread **q;
    for (q = &p->threads; *q; q = &(*q)->next)
        if (*q == t) { *q = t->next; break; }
}

void b32_proc_thread_unref(b32_process *p, b32_thread *t)
{
    if (--t->refs > 0) return;
    unlink_thread(p, t);
    free(t);
}

/* ---- threads the guest makes ------------------------------------------------------ */

static void thread_main(void *arg)
{
    b32_thread *t = (b32_thread *)arg;
    b32_process *p = t->proc;
    struct b32_sched *s = p->sched;

    tl_set(p, t);
    b32_proc_enter(p);
    while (t->suspend > 0 && !(t->cpu->stop_req & B32_STOP_DEAD)) b32_proc_block(p, B32_FOREVER);
    if (!(t->cpu->stop_req & B32_STOP_DEAD)) {
        uint32_t ret = 0;
        b32_exit_info info;
        b32_exit r;
        t->state = B32_THREAD_RUNNING;
        b32_pe_thread_notify(p, 2);
        r = b32_process_call(p, t->start, t->cdecl_start ? B32_CC_CDECL : B32_CC_STDCALL, &t->arg, 1, &ret, &info);
        if (r == B32_EXIT_NONE) {
            t->exit_code = ret;
        } else if (!t->exiting && !p->dying) {
            b32_proc_error(p, "thread %u stopped: exit %d at eip %08x", (unsigned)t->tid, (int)r, (unsigned)info.eip);
            t->exit_code = 0xC0000005u;
        }
        /* a thread that ended itself still tells the modules; one that was
         * ended from outside (TerminateThread, the process going) does not */
        if (!p->dying && t->exiting != 2) {
            t->cpu->stop_req &= ~B32_STOP_DEAD;
            b32_pe_thread_notify(p, 3);
        }
    }
    thread_teardown(p, t);
    t->state = B32_THREAD_DONE;
    tl_clear(p);
    b32_proc_notify(p);
    switch_to(p, &p->main_thread);      /* nobody's turn: the next thread to take it sets these */
    b32_proc_thread_unref(p, t);
    b32_hlock_lock(&s->m);
    s->live--;
    s->held = 0;
    b32_hcond_wake_all(&s->turn);
    b32_hcond_wake_all(&s->ev);
    b32_hlock_unlock(&s->m);
}

b32_thread *b32_proc_thread_create(b32_process *p, uint32_t start, uint32_t arg, uint32_t stack_size,
                                   int suspended, int cdecl_start)
{
    b32_thread *t = (b32_thread *)calloc(1, sizeof *t);
    if (!t) return NULL;
    b32_proc_go_mt(p);
    if (!thread_setup(p, t, stack_size)) { free(t); return NULL; }
    t->kind = 1;
    t->start = start;
    t->arg = arg;
    t->cdecl_start = cdecl_start;
    t->suspend = suspended ? 1 : 0;
    t->refs = 2;                         /* the caller's, and its own while it runs */
    t->next = p->threads;
    p->threads = t;
    b32_hlock_lock(&p->sched->m);
    p->sched->live++;
    b32_hlock_unlock(&p->sched->m);
    if (!b32_hthread_start(thread_main, t, B32_HOST_STACK)) {
        b32_hlock_lock(&p->sched->m);
        p->sched->live--;
        b32_hlock_unlock(&p->sched->m);
        thread_teardown(p, t);
        unlink_thread(p, t);
        free(t);
        b32_proc_error(p, "the host could not start a thread");
        return NULL;
    }
    return t;
}

int b32_proc_thread_resume(b32_process *p, b32_thread *t)
{
    int was = t->suspend;
    if (was > 0 && --t->suspend == 0) b32_proc_notify(p);
    return was;
}

int b32_proc_thread_exit(b32_process *p, uint32_t code)
{
    b32_thread *t = p->cur;
    if (t->kind != 1) return 0;
    t->exiting = 1;
    t->exit_code = code;
    t->cpu->stop_req |= B32_STOP_DEAD;
    t->cpu->jit_limit = 0;
    b32_cpu_request_exit(t->cpu, B32_EXIT_HOST);
    return 1;
}

void b32_proc_thread_kill(b32_process *p, b32_thread *t, uint32_t code)
{
    if (t->state == B32_THREAD_DONE || !t->cpu) return;
    t->exiting = 2;
    t->exit_code = code;
    t->cpu->stop_req |= B32_STOP_DEAD;
    t->cpu->jit_limit = 0;
    if (t == p->cur) b32_cpu_request_exit(t->cpu, B32_EXIT_HOST);
    b32_proc_notify(p);
}

void b32_proc_kill_all(b32_process *p)
{
    b32_thread *t;
    p->dying = 1;
    if (!p->mt) return;
    for (t = p->threads; t; t = t->next) {
        if (t == p->cur || !t->cpu) continue;
        t->cpu->stop_req |= B32_STOP_DEAD;
        t->cpu->jit_limit = 0;
    }
    if (p->cur != &p->main_thread) {
        p->main_thread.cpu->stop_req |= B32_STOP_DEAD;
        p->main_thread.cpu->jit_limit = 0;
    }
    b32_proc_notify(p);
}

/* ---- host threads ----------------------------------------------------------------- */

b32_status b32_process_thread_attach(b32_process *p)
{
    b32_thread *t;
    if (!p) return B32_ERR_INVAL;
    if (tl_find(p)) return B32_OK;
    t = (b32_thread *)calloc(1, sizeof *t);
    if (!t) return B32_ERR_NOMEM;
    t->proc = p;
    if (!tl_set(p, t)) { free(t); return B32_ERR_NOMEM; }
    b32_proc_go_mt(p);
    take(p, t);
    t->depth = 1;
    if (!thread_setup(p, t, 0)) {
        switch_to(p, &p->main_thread);
        tl_clear(p);
        drop(p);
        free(t);
        return B32_ERR_NOMEM;
    }
    p->cpu = t->cpu;
    p->teb = t->teb;
    t->kind = 2;
    t->state = B32_THREAD_RUNNING;
    t->refs = 1;
    t->next = p->threads;
    p->threads = t;
    b32_pe_thread_notify(p, 2);
    b32_proc_leave(p);
    return B32_OK;
}

void b32_process_thread_detach(b32_process *p)
{
    b32_thread *t;
    if (!p) return;
    t = tl_find(p);
    if (!t || t->kind != 2) return;
    b32_proc_enter(p);
    if (!p->dying) b32_pe_thread_notify(p, 3);
    thread_teardown(p, t);
    t->state = B32_THREAD_DONE;
    tl_clear(p);
    b32_proc_notify(p);
    switch_to(p, &p->main_thread);
    b32_proc_thread_unref(p, t);
    drop(p);
}

/* ---- the process's start and end -------------------------------------------------- */

static b32_hlock uid_lock = B32_HLOCK_INIT;
static uint64_t last_uid;

void b32_sched_create(b32_process *p)
{
    struct b32_sched *s = (struct b32_sched *)calloc(1, sizeof *s);
    if (s) {
        b32_hlock_init(&s->m);
        b32_hcond_init(&s->turn);
        b32_hcond_init(&s->ev);
    }
    p->sched = s;
    b32_hlock_lock(&uid_lock);
    p->uid = ++last_uid;
    b32_hlock_unlock(&uid_lock);
}

void b32_sched_destroy(b32_process *p)
{
    struct b32_sched *s = p->sched;
    if (!s) return;
    b32_hcond_destroy(&s->ev);
    b32_hcond_destroy(&s->turn);
    b32_hlock_destroy(&s->m);
    free(s);
    p->sched = NULL;
}

void b32_proc_threads_stop(b32_process *p)
{
    struct b32_sched *s = p->sched;
    if (!p->mt) return;
    b32_proc_kill_all(p);
    /* the guest's threads end at their next instruction boundary, or as
     * soon as their wait notices */
    for (;;) {
        int live;
        b32_hlock_lock(&s->m);
        live = s->live;
        b32_hlock_unlock(&s->m);
        if (!live) break;
        b32_proc_block(p, 20000);
    }
}

void b32_proc_threads_destroy(b32_process *p)
{
    /* what is left: finished threads with open handles, and host threads
     * that never detached */
    while (p->threads) {
        b32_thread *t = p->threads;
        p->threads = t->next;
        if (t == p->cur) switch_to(p, &p->main_thread);
        thread_teardown(p, t);
        free(t);
    }
    if (p->mt) tl_clear(p);
}
