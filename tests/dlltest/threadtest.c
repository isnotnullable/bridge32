/*
 * Guest threads, on a real DLL (tests/dll/threaddll.c, built by a 32-bit
 * Windows compiler): threads the guest makes with CreateThread, critical
 * sections, events, a mutex, a semaphore, TLS, exit codes, the thread
 * notifications a DLL gets, host threads that call into one process at the
 * same time, and a process that stays single-threaded.
 *
 * Usage: b32_threadtest DLL-DIR   (or set BRIDGE32_TEST_DLL_DIR)
 * Exits 77 (skipped) when no directory is given. With BRIDGE32_JIT=0 in
 * the environment the same tests run on the interpreter.
 *
 * SPDX-License-Identifier: MIT
 * Copyright (c) 2026 isnotnullable
 */
#if !defined(_WIN32) && !defined(_POSIX_C_SOURCE)
#  define _POSIX_C_SOURCE 200809L   /* nanosleep */
#endif
#include "b32test.h"
#include "bridge32/bridge32.h"

#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
typedef HANDLE host_thread;
#  define HOST_THREAD_FN(name) static DWORD WINAPI name(LPVOID arg)
#  define HOST_THREAD_RET return 0
static int host_start(host_thread *t, LPTHREAD_START_ROUTINE fn, void *arg)
{
    *t = CreateThread(NULL, 0, fn, arg, 0, NULL);
    return *t != NULL;
}
static void host_join(host_thread t) { WaitForSingleObject(t, INFINITE); CloseHandle(t); }
static void host_sleep_ms(unsigned ms) { Sleep(ms); }
#else
#  include <pthread.h>
#  include <time.h>
typedef pthread_t host_thread;
#  define HOST_THREAD_FN(name) static void *name(void *arg)
#  define HOST_THREAD_RET return NULL
static int host_start(host_thread *t, void *(*fn)(void *), void *arg) { return pthread_create(t, NULL, fn, arg) == 0; }
static void host_join(host_thread t) { pthread_join(t, NULL); }
static void host_sleep_ms(unsigned ms)
{
    struct timespec ts;
    ts.tv_sec = ms / 1000;
    ts.tv_nsec = (long)(ms % 1000) * 1000000L;
    nanosleep(&ts, NULL);
}
#endif

int b32t_failed;
long b32t_checks;

static const char *dll_dir;
static int verbose;

static void logger(void *user, b32_log_level level, const char *msg)
{
    (void)user;
    if (verbose || level >= B32_LOG_WARN) printf("    [%d] %s\n", (int)level, msg);
}

typedef struct { b32_process *p; b32_module *m; } ctx;

static int setup(ctx *x)
{
    char path[1024];
    b32_process_config pc;
    b32_win32_config wc;
    FILE *f;
    long n;
    void *data;
    b32_status st;

    memset(x, 0, sizeof *x);
    memset(&pc, 0, sizeof pc);
    pc.log = logger;
    x->p = b32_process_create(&pc);
    if (!x->p) return 0;
    memset(&wc, 0, sizeof wc);
    if (b32_process_add_win32(x->p, &wc) != B32_OK) return 0;
    snprintf(path, sizeof path, "%s/threaddll.dll", dll_dir);
    f = fopen(path, "rb");
    if (!f) { printf("    cannot open %s\n", path); return 0; }
    fseek(f, 0, SEEK_END);
    n = ftell(f);
    fseek(f, 0, SEEK_SET);
    data = malloc((size_t)n);
    if (!data || fread(data, 1, (size_t)n, f) != (size_t)n) { fclose(f); free(data); return 0; }
    fclose(f);
    st = b32_process_load(x->p, "threaddll.dll", data, (size_t)n, 0, &x->m);
    free(data);
    if (st != B32_OK) printf("    load: %s\n", b32_process_last_error(x->p));
    return st == B32_OK;
}

static int call(ctx *x, const char *name, unsigned nargs, uint32_t a0, uint32_t a1, uint32_t a2)
{
    uint32_t args[3], r = 0, fn = b32_module_export(x->m, name);
    b32_exit e;
    args[0] = a0; args[1] = a1; args[2] = a2;
    if (!fn) { printf("    no export %s\n", name); return -99999; }
    e = b32_process_call(x->p, fn, B32_CDECL, args, nargs, &r, NULL);
    if (e != B32_EXIT_NONE) { printf("    %s: exit %d: %s\n", name, (int)e, b32_process_last_error(x->p)); return -99998; }
    return (int)r;
}

static int var(ctx *x, const char *name)
{
    int32_t v = -1;
    b32_mem_read(b32_process_mem(x->p), b32_module_export(x->m, name), &v, 4);
    return v;
}

/* ---- tests ------------------------------------------------------------------ */

static void t_single(void)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(call(&x, "th_single", 0, 0, 0, 0), 0);
    /* nothing a single-threaded DLL does changes how the process runs */
    CHECK_EQ(b32_process_threaded(x.p), 0);
    CHECK_EQ(var(&x, "th_attach"), 0);
    b32_process_destroy(x.p);
}

static void t_counter(void)
{
    ctx x;
    int unlocked;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(b32_process_threaded(x.p), 0);
    CHECK_EQ(call(&x, "th_counter", 3, 8, 200, 1), 1600);
    CHECK_EQ(b32_process_threaded(x.p), 1);
    /* without the critical section the same code loses updates, which shows
     * that the threads really interleave */
    unlocked = call(&x, "th_counter", 3, 8, 2000, 0);
    CHECK(unlocked > 0 && unlocked < 16000);
    /* every thread was announced to the DLL and its TLS callback */
    CHECK_EQ(var(&x, "th_attach"), 16);
    CHECK_EQ(var(&x, "th_detach"), 16);
    CHECK_EQ(var(&x, "th_tls_attach"), 16);
    CHECK_EQ(var(&x, "th_tls_detach"), 16);
    b32_process_destroy(x.p);
}

static void t_spin(void)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(call(&x, "th_spin", 0, 0, 0, 0), 7);
    b32_process_destroy(x.p);
}

static void t_tls(void)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(call(&x, "th_tls", 1, 12, 0, 0), 12);
    b32_process_destroy(x.p);
}

static void t_objects(void)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(call(&x, "th_pingpong", 1, 300, 0, 0), 600);
    CHECK_EQ(call(&x, "th_semaphore", 1, 50, 0, 0), 50);
    CHECK_EQ(call(&x, "th_exit", 0, 0, 0, 0), 77);
    b32_process_destroy(x.p);
}

/* host threads calling into one process at the same time */
typedef struct { ctx *x; int tag, iters, result; volatile int attach; } worker;
static volatile int work_go;

HOST_THREAD_FN(work_main)
{
    worker *wk = (worker *)arg;
    wk->attach = b32_process_thread_attach(wk->x->p) == B32_OK ? 1 : -1;
    while (!work_go) host_sleep_ms(1);
    if (wk->attach > 0) {
        int i, r = -1;
        for (i = 0; i < 4; i++) {
            r = call(wk->x, "th_work", 2, (uint32_t)wk->iters / 4, (uint32_t)wk->tag, 0);
            if (r <= 0) break;
        }
        wk->result = r;
        b32_process_thread_detach(wk->x->p);
    }
    HOST_THREAD_RET;
}

static void t_host_threads(void)
{
    enum { N = 6, ITERS = 400 };
    ctx x;
    worker wk[N];
    host_thread th[N];
    int i, k, main_id;
    if (!setup(&x)) { CHECK(0); return; }
    work_go = 0;
    for (i = 0; i < N; i++) {
        wk[i].x = &x; wk[i].tag = 100 + i; wk[i].iters = ITERS; wk[i].result = -1; wk[i].attach = 0;
        CHECK(host_start(&th[i], work_main, &wk[i]));
    }
    /* a thread attaches to a process that is still single-threaded only
     * while nothing else is inside it: wait for them, then all run at once */
    for (i = 0; i < N; i++) while (!wk[i].attach) host_sleep_ms(1);
    work_go = 1;
    /* this thread uses the process too, unattached: the guest's first thread */
    main_id = call(&x, "th_work", 2, ITERS, 99, 0);
    for (i = 0; i < N; i++) host_join(th[i]);
    CHECK_EQ(b32_process_threaded(x.p), 1);
    CHECK(main_id > 0);
    for (i = 0; i < N; i++) {
        CHECK(wk[i].attach > 0);
        CHECK(wk[i].result > 0 && wk[i].result != main_id);
        for (k = 0; k < i; k++) CHECK(wk[i].result != wk[k].result);    /* a thread id each */
    }
    CHECK_EQ(call(&x, "th_work_total", 0, 0, 0, 0), (N + 1) * ITERS);
    CHECK_EQ(var(&x, "th_attach"), N);
    CHECK_EQ(var(&x, "th_detach"), N);
    b32_process_destroy(x.p);
}

/* a host function that waits lets the other guest threads run meanwhile */
static volatile int blk_flag;

static void blk_wait(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    int spins = 0;
    (void)user; (void)args;
    b32_process_blocking_begin(p);
    while (!blk_flag && spins < 5000) { host_sleep_ms(1); spins++; }
    b32_process_blocking_end(p);
    ret->i = blk_flag ? 100 : -1;
}
static void blk_set(b32_process *p, void *user, const b32_val *args, b32_val *ret)
{
    (void)p; (void)user; (void)args;
    blk_flag = 1;
    ret->i = 5;
}

static void t_blocking(void)
{
    ctx x;
    uint32_t wait_fn, set_fn;
    if (!setup(&x)) { CHECK(0); return; }
    blk_flag = 0;
    wait_fn = b32_process_host_callback(x.p, B32_CDECL, "i(i)", blk_wait, NULL);
    set_fn = b32_process_host_callback(x.p, B32_CDECL, "i(i)", blk_set, NULL);
    CHECK(wait_fn && set_fn);
    CHECK_EQ(call(&x, "th_blocking", 2, wait_fn, set_fn, 0), 105);
    b32_process_destroy(x.p);
}

/* destroying a process ends threads that would never end by themselves */
static void t_destroy_running(void)
{
    ctx x;
    if (!setup(&x)) { CHECK(0); return; }
    CHECK_EQ(call(&x, "th_leave_running", 0, 0, 0, 0), 3);
    host_sleep_ms(20);
    b32_process_destroy(x.p);
}

static const b32t_case cases[] = {
    { "thread.single", t_single },
    { "thread.counter", t_counter },
    { "thread.spin", t_spin },
    { "thread.tls", t_tls },
    { "thread.objects", t_objects },
    { "thread.host_threads", t_host_threads },
    { "thread.blocking", t_blocking },
    { "thread.destroy_running", t_destroy_running },
    B32T_END
};

int main(int argc, char **argv)
{
    const b32t_case *t;
    int run = 0, failed = 0, i;
    setvbuf(stdout, NULL, _IONBF, 0);
    for (i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "-v")) verbose = 1;
        else dll_dir = argv[i];
    }
    if (!dll_dir) dll_dir = getenv("BRIDGE32_TEST_DLL_DIR");
    if (!dll_dir || !*dll_dir) {
        printf("no test DLL directory given: skipped\n");
        return 77;
    }
    for (t = cases; t->name; t++) {
        b32t_failed = 0;
        printf("run  %s\n", t->name);
        t->fn();
        run++;
        if (b32t_failed) { failed++; printf("FAIL %s\n", t->name); }
        else printf("ok   %s\n", t->name);
    }
    printf("%d tests, %d failed, %ld checks\n", run, failed, b32t_checks);
    return failed ? 1 : 0;
}
