/* Experiment, not part of the library: can a native 64-bit process run 32-bit
   x86 code by far-calling a 32-bit code segment (selector 0x23), and what does
   a crossing cost? Each mode runs in its own process so that a crash in one
   does not hide the others. stubs.h is assembled from stubs.S (see README.md). */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include "stubs.h"

#ifdef _WIN32
#include <windows.h>
#define MSABI
static void *low_alloc(size_t n, int exec) {
    for (uintptr_t a = 0x10000000u; a < 0x70000000u; a += 0x01000000u) {
        void *p = VirtualAlloc((void *)a, n, MEM_RESERVE | MEM_COMMIT,
                               exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
        if (p) return p;
    }
    return NULL;
}
static double now_ns(void) {
    LARGE_INTEGER f, c; QueryPerformanceFrequency(&f); QueryPerformanceCounter(&c);
    return (double)c.QuadPart * 1e9 / (double)f.QuadPart;
}
#else
#define _GNU_SOURCE
#include <sys/mman.h>
#include <time.h>
#include <pthread.h>
#define MSABI __attribute__((ms_abi))
#ifndef MAP_32BIT
#define MAP_32BIT 0x40
#endif
static void *low_alloc(size_t n, int exec) {
    void *p = mmap(0, n, PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0),
                   MAP_PRIVATE | MAP_ANONYMOUS | MAP_32BIT, -1, 0);
    return p == MAP_FAILED ? NULL : p;
}
static double now_ns(void) {
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec * 1e9 + t.tv_nsec;
}
#endif

#pragma pack(push, 1)
typedef struct { uint32_t off; uint16_t sel; } farptr;
#pragma pack(pop)
typedef uint32_t (MSABI *thunk_fn)(void *stack_top, farptr *target);

#define STACK_SIZE 0x100000
static unsigned char *code;          /* low, executable */
static thunk_fn enter32;
static unsigned char *p_stub64, *p_basic, *p_long, *p_fault, *p_recover, *p_cb, *p_cbloop;
static volatile long cb_count;

static int MSABI callback(void) { cb_count++; return 41; }

static void patch(unsigned char *p, size_t n, const void *pat, const void *val, size_t len) {
    for (size_t i = 0; i + len <= n; i++)
        if (!memcmp(p + i, pat, len)) { memcpy(p + i, val, len); return; }
    printf("patch pattern not found\n"); exit(3);
}
static unsigned char *put(unsigned char **at, const unsigned char *src, size_t n) {
    unsigned char *p = *at; memcpy(p, src, n); *at = p + ((n + 15) & ~(size_t)15); return p;
}
static void *new_stack(void) {
    unsigned char *s = low_alloc(STACK_SIZE, 0);
    if (!s) { printf("no low stack\n"); exit(3); }
    return s + STACK_SIZE - 256;
}
static uint32_t run(void *stack, unsigned char *c32) {
    farptr fp; fp.off = (uint32_t)(uintptr_t)c32; fp.sel = 0x23;
    return enter32(stack, &fp);
}
static void setup(void) {
    code = low_alloc(0x10000, 1);
    if (!code) { printf("no executable memory below 4 GiB\n"); exit(3); }
    unsigned char *at = code;
    enter32   = (thunk_fn)(void *)put(&at, thunk, sizeof thunk);
    p_stub64  = put(&at, stub64, sizeof stub64);
    p_basic   = put(&at, c_basic, sizeof c_basic);
    p_long    = put(&at, c_long, sizeof c_long);
    p_fault   = put(&at, c_fault, sizeof c_fault);
    p_recover = put(&at, c_recover, sizeof c_recover);
    p_cb      = put(&at, c_cb, sizeof c_cb);
    p_cbloop  = put(&at, c_cbloop, sizeof c_cbloop);
    uint64_t pat64 = 0x1122334455667788ull, cbaddr = (uint64_t)(uintptr_t)callback;
    patch(p_stub64, sizeof stub64, &pat64, &cbaddr, 8);
    uint32_t pat32 = 0xaabbccddu, stubaddr = (uint32_t)(uintptr_t)p_stub64;
    patch(p_cb, sizeof c_cb, &pat32, &stubaddr, 4);
    patch(p_cbloop, sizeof c_cbloop, &pat32, &stubaddr, 4);
    printf("low code at %p\n", (void *)code);
}

#ifdef _WIN32
static volatile DWORD seen_code; static volatile unsigned seen_cs; static volatile int seen;
static LONG CALLBACK veh(EXCEPTION_POINTERS *e) {
    if (e->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        e->ContextRecord->Rip == (DWORD64)(uintptr_t)p_fault) {
        seen = 1; seen_code = e->ExceptionRecord->ExceptionCode; seen_cs = e->ContextRecord->SegCs;
        e->ContextRecord->Rip = (DWORD64)(uintptr_t)p_recover;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
static DWORD WINAPI thread_main(LPVOID arg) { *(uint32_t *)arg = run(new_stack(), p_long); return 0; }
#else
static void *thread_main(void *arg) { *(uint32_t *)arg = run(new_stack(), p_long); return 0; }
#endif

int main(int argc, char **argv) {
    const char *mode = argc > 1 ? argv[1] : "basic";
    setvbuf(stdout, NULL, _IONBF, 0);
    printf("== %s ==\n", mode);
    setup();
    void *stack = new_stack();
    if (!strcmp(mode, "basic")) {
        uint32_t r = run(stack, p_basic);
        printf("result %u (3 = the code ran in 32-bit mode; 0 = it ran as 64-bit code)\n", r);
        return r == 3 ? 0 : 1;
    }
    if (!strcmp(mode, "time")) {
        long n = 5000000; volatile uint32_t s = 0;
        double t0 = now_ns();
        for (long i = 0; i < n; i++) s += run(stack, p_basic);
        double t1 = now_ns();
        printf("host -> guest -> host round trip: %.1f ns\n", (t1 - t0) / n);
        return s == 3u * n ? 0 : 1;
    }
    if (!strcmp(mode, "long")) {
        double t0 = now_ns();
        uint32_t r = run(stack, p_long);
        double t1 = now_ns();
        printf("result %08x (expect 80000000) after %.2f s in 32-bit mode\n", r, (t1 - t0) / 1e9);
        return r == 0x80000000u ? 0 : 1;
    }
    if (!strcmp(mode, "callback")) {
        uint32_t r = run(stack, p_cb);
        printf("result %u (expect 42), callbacks %ld\n", r, cb_count);
        return r == 42 && cb_count == 1 ? 0 : 1;
    }
    if (!strcmp(mode, "cbtime")) {
        uint32_t n = 5000000, pat = 0x55667788u;
        patch(p_cbloop, sizeof c_cbloop, &pat, &n, 4);
        double t0 = now_ns();
        run(stack, p_cbloop);
        double t1 = now_ns();
        printf("guest -> host function -> guest round trip: %.1f ns (%ld calls)\n", (t1 - t0) / n, cb_count);
        return cb_count == (long)n ? 0 : 1;
    }
    if (!strcmp(mode, "threads")) {
        uint32_t r[4] = {0}; int ok = 1;
#ifdef _WIN32
        HANDLE h[4];
        for (int i = 0; i < 4; i++) h[i] = CreateThread(NULL, 0, thread_main, &r[i], 0, NULL);
        WaitForMultipleObjects(4, h, TRUE, INFINITE);
#else
        pthread_t h[4];
        for (int i = 0; i < 4; i++) pthread_create(&h[i], NULL, thread_main, &r[i]);
        for (int i = 0; i < 4; i++) pthread_join(h[i], NULL);
#endif
        for (int i = 0; i < 4; i++) { printf("thread %d: %08x\n", i, r[i]); ok &= r[i] == 0x80000000u; }
        return ok ? 0 : 1;
    }
#ifdef _WIN32
    if (!strcmp(mode, "fault")) {
        AddVectoredExceptionHandler(1, veh);
        uint32_t r = run(stack, p_fault);
        printf("handler ran: %d, exception %08lx, SegCs %02x; result %02x (expect 77: resumed in 32-bit code)\n",
               seen, (unsigned long)seen_code, seen_cs, r);
        return seen && r == 0x77 ? 0 : 1;
    }
    if (!strcmp(mode, "info")) {
        printf("mitigation / version info\n");
        system("ver");
        return 0;
    }
#endif
    printf("unknown mode\n");
    return 2;
}
